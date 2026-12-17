# ADSP-21478 (IF-DSP IC202): chip coverage of the SHARC model for custom DSP firmware

Date 2026-11-23. Goal: the user writes their own IF-DSP firmware, so the SHARC model
(`qemu-machine/src/sharc_core.c`, `sharc_iop.c`, `sharc.c`, `sharc_aot.inc`) must behave as the
ADSP-21478 does for arbitrary bare-metal code, as wired on the IC-705 main board, not only on
the paths Icom's DSP program 3.06 takes. This is the peripheral audit (style of
`rza1h_peripherals.md`), what was implemented in this pass, the bare-metal test suite and what
is left.

Sources (tags): **[HWR]** ADSP-214xx SHARC Processor Hardware Reference rev 1.1 (appendix B
register list with reset values, appendix A bit tables, chapter text); **[PGR]** SHARC Processor
Programming Reference rev 2.4; **[SM]** IC-705 service manual p.81 (MAIN UNIT 2/8, IC202 ball
map with the not-connected balls marked X), p.83/p.85; **[AK]** AKM AK4951 datasheet
014008541-E-01; **[DS]** ADSP-21477/21478/21479 data sheet rev E (March 2024); **[AN]** silicon anomaly
list NR004019I rev I (January 2018); **[C]** confirmed by Icom's program / a run; **[G]** inference.
Pass 2 (later on 2026-11-23, after the data sheet and the anomaly list became available) is
marked "pass 2". The PDFs (text via a poppler container, image `q705-tools-poppler:1`) are kept in
local folders (not published).

## 1. IC202 on the board (SM p.81, ball map read off the schematic)

| Function | Balls / nets | Consequence for firmware |
|---|---|---|
| Clock | CLKIN = MCLK 12.288 MHz from the FPGA; XTAL not connected; CLK_CFG1 = 1 (R208 pull-up), CLK_CFG0 = 0 -> x16 at reset | PMCTL resets to PLLM 16 / CRAT 10 (196.6 MHz) |
| Boot | BOOT_CFG2-0 = 000 (pull-downs) = SPI slave boot from the CPU via the FPGA | modelled (faithful boot, `sharc_core.md`) |
| Reset | RESET = DRESD (CPU P7_5); RESETOUT/RUNRSTIN not connected | |
| DAI | P01 DFR_RXIF, P02 DCX_REC, P03 DFX_TXIF, P04 BCLK, P05 DCX_LAN, P06 DFR_WFM, P07 DFR_SCIF, P08 DDR_DVO, P09 DCR_PLAY, P10 DCX_FMT, P11 DAR_MIC2, P12 DAX_DET2, P13 DAX_DET1, P14 FRM, P19 DAR_MIC1, P20 DDX_DVI; **P15-P18 not connected** | SPORT data / clock / FS only through these nets |
| DPI | P01-P04 SPI (RBT_* via the FPGA to IC553), P05-P08 SPIB (CPU link), P10/P11 SCL2/SDAT2 (IC301), P12 PSVS, P13/P14 SCL/SDAT (IC251); **P09 not connected** | UART / timer / PWM outputs have no free DPI ball |
| AMI (EPDATA = 011 -> FLAG15-0) | DATA0 PSVS, DATA1 HSK1, DATA2 HSK0, DATA3 RTD, DATA4 TXFS, DATA5 RXTHRUS, DATA6 SCS_DAC, DATA7 SCS_ADC, ADDR0 RBT_CS_IF, ADDR1 SCS_ATT, ADDR2 RXATTS, ADDR3 PDN_CODEC1, ADDR4 PDN_CODEC2, ADDR5 AFOS [G: the AFOS line ends near ADDR5], ADDR6 DACTLS; the other AMI balls, AMI_RD/WR/ACK, MS0/1, SDRAM balls not connected | no external memory; FLAG0-15 are the board's control lines |
| FLAG0-3 balls (F13, B13, E14, C12) | **not connected** | IRQ2-0 (FLAG0-2) and TMREXP (FLAG3) have no effect on this board |
| Watchdog | WDT_CLKIN, WDT_CLKO, WDTRSTO **not connected** | only the internal RC oscillator can clock it; no external reset line |
| RTC | RTXI / RTXO not connected (no crystal), VDD_RTC = 3.3 V | the RTC cannot run |
| Shift register | SR_* balls not connected | unused |
| JTAG | TCK/TMS/TDI/TDO/TRST/EMU to the test points | not modelled |

## 2. Block status

Legend: **done** = datasheet-level model; **partial** = what is missing is listed; **regs** =
registers with reset values / read-only bits, no function; **absent**. "Wired" = has a function
on the IC-705 board (section 1). "This pass" marks what changed on 2026-11-23.

### 2.1 Core (`sharc_core.c`, see `sharc_core.md` for the details)

| Block | Wired | Status | Model / gaps |
|---|---|---|---|
| Instruction set (ISA 48-bit, VISA 16/32/48) | - | done | all types 1-25 of PGR ch. 9/10, VISA length decode identical to ghidra-sharc on Icom's program [C]; difftest vs MAME compute; 16 instruction tests |
| Compute units, SIMD (PEx/PEy), MR accumulators, bit FIFO | - | done | 40-bit extended precision not kept (RND32 behaviour); float ALU rounding mode TRUNC not applied to float add (host round-to-nearest); RECIPS/RSQRTS use the ROM seed tables; **pass 4**: a float multiply overflow sets MVS (was MOS; PGR 11 "Fn = Fx * Fy", p. A STKY "for floating-point results ... MV and MVS"). **Pass 5**: float underflow is also flagged when the host rounds the result to zero: Fn = Fx * Fy of two non-zero inputs giving 0 sets MU / MUS (PGR 11-57 "MU: unbiased exponent of the result < -126"; interpreter and the register-cached fast path), SCALB below the denormal range sets AUS (PGR 11-34). An add / subtract cannot round to zero from normal inputs (IEEE), so AUS there stays "denormal result" |
| DAGs, circular buffers, bit reverse, long-word pairs, broadcast | - | done | |
| Sequencer: delayed branches, DO loops (LCE / arithmetic), 6-deep loop, 30-deep PC, 15-deep status stacks | - | done | pipeline effect latencies only where programs depend on them (SYSCTL, arithmetic loops) |
| Interrupt controller (IRPTL / LIRPTL / IMASK / IMASKP, NESTM, IRPTEN, IVT at 0x8C000) | - | done | |
| IICDI (MODE2.IIRAE: any core IOP access; MODE2.U64MAE: unaligned LW) | - | **done** | STKYx.IIRA + IICDI (pass 1); **pass 4**: a forced long-word (LW) access to an odd normal-word address with MODE2.U64MAE (bit 21) sets STKYx.U64MA (bit 20) and latches IICDI on every such access, like IIRA (PGR 7-25, A-7 table A-2, table B-2); the data moved stay the aligned pair (the PGR does not define them). Only the LW paths (`mem_read64` / `mem_write64`, normal-word case) test it. sharcbm `t_fpx` |
| SOVFI (PC stack full, status / loop stack overflow) | - | **done (this pass)** | raised where PCFL / SSOV / LSOV are set |
| SPERRI | DAI | **done (this pass)** | from the SPORT error logic |
| FIXI, FLTOI, FLTUI, FLTII | - | **done (pass 4)** | raised when a computation sets AOS/MOS, AVS/MVS, AUS/MUS, AIS/MIS (either PE) from 0 to 1 (PGR table B-2, tables 3-10 / 3-11 p.3-43; "ISRs must clear their interrupt's sticky bit so the processor can detect a reoccurrence", A-21); masked, the IRPTL bit (23-26) is still latched. A program's own STKYx/y write raises nothing (choice). Latched at the instruction, taken at the next boundary like the other core interrupts (the hardware starts "two cycles after", PGR 3-42: not modelled). Cost: `stky_set()` tests the old bit only on the exception paths; the edge (`stky_edge`) is cold. Register-cached regions run the same compute code on their local STKY, so a masked edge latches IRPTL in the instruction; while any of the four is unmasked in IMASK no translated block is used (`fpi_gate`: an IMASK write that changes that flushes the decodes, `aot_lookup_verify` refuses), so the interrupt is taken exactly as in the interpreter. Icom's program keeps them masked: its runs now end with FLTOI / FLTUI / FLTII latched in IRPTL (0x07000000) [C]. sharcbm `t_fpx` |
| BKPI, EMUI, EMUIDLE, emulation / JTAG | JTAG pads | absent | |
| IRQ2-0 | FLAG0-2 balls NC | **done (this pass), no board signal** | SYSCTL.IRQxEN, MODE2.IRQxE edge (falling) / level (active low, re-requested while low); driven by `sharc_iop_set_flag_pin()` (tests); the 705 leaves the balls open |
| Core timer TPERIOD / TCOUNT, TMZHI / TMZLI | - | done | |
| TMREXP | FLAG3 ball NC | **done (this pass)** | SYSCTL.TMREXPEN; counted only (no board net) |
| FLAGS register, FLAG0-15 via AMI (EPDATA = 011) | yes | done | pin <-> flag map per HWR table 24-15 [C] |
| Instruction cache (CADIS, CAFRZ) | - | absent | functionally invisible; no timing |
| Memory: 4 blocks, long / normal / short / 48-bit aliasing, IMDW 40-bit blocks | - | **done (pass 4)**: the 21478 map | SRAM only where data sheet table 4 p.7 has it: normal words block 0 0x92000-0x99FFF, block 1 0xB2000-0xB9FFF, block 2 0xC0000-0xC3FFF, block 3 0xE0000-0xE3FFF (and their short / long / 48-bit aliases: the same 16-bit columns). ROM 0x80000-0x8FFFF / 0xA0000-0xAFFFF ("reserved" on the 21478, table 4 note 1) and the rest of each block are reserved. The HWR / PGR define no response to such an access (PGR 7-3 and 7-10 only list RAM, ROM and reserved space; the only illegal-access detection is IIRA / U64MA, PGR 7-25, and the DMA cannot raise IICDI), so the model raises nothing, ignores writes (core and DMA), reads 0 and fetches zero words (NOP). Model: the backing columns stay zero; the code map marks their 64-short chunks (CM_NORAM), so a write leaves its fast path at the codemap test it already had and `noram_fix` clears it again; reads need no test. sharcbm `t_mem` (18 checks). Icom's program stays inside the SRAM [C: ref_check identical]. No ROM image (boot mode 011 not modelled) |
| External memory (AMI banks, SDRAM controller) | AMI balls used as FLAGs | regs (reset values) | no external memory on the 705 |

### 2.2 I/O processor (`sharc_iop.c`)

| Block | HWR | Wired | Status | Model / gaps |
|---|---|---|---|---|
| Register file, reset values, read-only bits | App. B | - | **done (this pass)** | appendix-B non-zero reset values (now incl. PMCTL from the CLK_CFG straps, SRCRAT0/1, DIRSTAT, UART0 IIR/LSR/MODE), RO / RW1C bits of the modelled blocks; UART0MODE reset 0x20 (bit table) where the register list says 0x1 [conflict in the HWR] |
| PICR0-3 programmable interrupts | 2, A-13 | - | **done** | 31-source table A-6; selection 11111 = software interrupt (raised on the write, this pass) |
| DAI system interrupt controller (DAI_IRPTL_H/L, IMASK_RE/FE/PRI) | 2-6 | FRM | partial (pass 2) | DAI_INT_22-31 from SRU_EXT_MISCB/A: an input routed from FRM (DAI_PB14_O, the FPGA's frame) or a master SPORT's FS latches a rising and a falling edge per frame (RE/FE masks, PRI -> DAIHI / DAILI); latches read-to-clear. Not generated: IDP, S/PDIF, ASRC sources and other pin edges |
| DPI system interrupt controller (DPI_IRPTL, IMASK_RE/FE) | 2-6, A-19 | PSVS | **done (this pass)** | DPI_INT13-5 from SRU2 MISCB8-0 edges, DPI_INT0/2/4 = UART TX / RX, TWI events; DPI_IRPTL read clears, the DPII output edge goes through PICR. PSVS reaches it on DPI_P12 (Icom: MISCB1 -> bit 6) |
| SRU (DAI) groups A/B/C/D/F | A-123..A-150 | yes | **done for SPORTs (this pass)** | clock, FS and data routing of SPORT0-7 decoded (pins with board nets, internal loopback, LOW/HIGH, pin enables incl. SPORTx_*_PBEN_O); routes to SRC/IDP/S/PDIF/PCG stored only; DAI_PIN_STAT stored |
| SRU2 (DPI) groups A/B/C | A-246..A-250 | yes | **done (this pass)** | DPI pin levels (driven pins from their source, PSVS, idle high otherwise), MISCB, timer inputs/outputs, UART RX source, FLAG4-15 outputs, TWI bus selection; DPI_PIN_STAT computed. SPI/SPIB signals are not re-routable (the model assumes the board routing) |
| SPORT0-7 standard / I2S / left-justified | 11, A-157 | yes (FPGA, codecs, DV-DSP, CPU) | **done** | 2-stage TX / RX buffers for core transfers with DXS, BHD (a full / empty access logs instead of stalling the core), "not full / not empty" interrupts, SLEN 3-32, DTYPE zero fill / sign extension, **G.711 mu-law / A-law companding** (A channels, standard mode; pass 2), LSBF, PACK, SPTRAN, L/R slots, SPEN flush; DMA (standard + chained, PCI) unchanged; frame clock: the FPGA's 48 kHz BCLK/FRM, own period for masters from DIVx, slaves of another SPORT, **PCG A/B clock / FS** (pass 2), SPL loopback pair; **DIFS = 0 data-dependent FS** and **FSERR (SLEN > FSDIV)** for internal frame syncs (pass 2). Accepted without effect on the word data: FS polarity (LFS), late FS (LAFS), CKRE, FS_BOTH outside DIFS = 0, I2SEFE, ETDINTEN. Not modelled: premature external FS errors, DMA prefetch into the buffer (would move Icom's TX words by up to two slots; not done) |
| SPORT multichannel (TDM), SPxCS, SPMCTL | 11, A-168 | - | partial | MCEA/MCEB, NCH, channel selects set the words per frame; SPMCTL DMA status bits; CHNL reads 0; MFD, per-channel compand selects (SPxCCSx) not modelled; on the board's 64-BCLK frame only 2 x 32-bit slots exist [G] |
| SPORT errors SPERRCTLx / SPERRSTAT | A-172 | - | **done (this pass)** | DERRx underflow / overflow, enables, RW1C clears SPEN / MCE and DERR, global status, SPERRI |
| SPI (primary) | 16, A-115 | P01-P04 (IC553 via the FPGA) | **done (pass 2)**, no MODF | master core transfers TIMOD 01 / 00 and DMA (incl. chaining) timed at SPIBAUD (bit = 4 BAUDR PCLK, BAUDR >= 2: datasheet p.54 tSPICLKM >= 8 tPCLK): SPIF clear while shifting, RXSPI / RXS / SPIF at the end, a TXSPI write while busy waits (TXS), ROVF with GM; DMA data moves at the start, SPIDMAS / SPIF / interrupt at the end of the last word [G]; slave: receive DMA FIFO (boot), transmit from TX DMA / TXSPI / underflow (TUNF, SENDZ), ROVF / GM; SPI NOR model. **MODF (pass 3)**: an enabled master with ISSEN whose SPI_DS_I (SRU2) is low sets SPISTAT.MME, SPIDMAC.SPIMME and the SPI interrupt. Missing: CPHA/CPOL (no effect on words) |
| SPIB | 16 | P05-P08 (CPU RSPI3) | partial (pass 2) | slave with byte-wise WL, chained RX/TX DMA, TX prefetch, SPIF/RXS/TXS/ROVF [C]; master core transfers timed at SPIBAUDB with MISO high (the 705 has no slave on SPIB); master DMA and slave TUNF not modelled |
| GP timers 0/1 | 17, A-264 | outputs only via DPI (no free ball) | **done (this pass)** | PWM_OUT (period / width, PULSE, PRDCNT single pulse, invalid settings -> OVF+IRQ), WDTH_CAP (period / width capture, overflow), EXT_CLK (edge counting), TMSTAT RW1C and EN/DIS pairs, TMxCNT reads, GPTMR0I/1I, TIMERx_O / TIMERx_I through SRU2 |
| UART0 | 21, A-232 | no free DPI ball | **done (pass 2)** | 16550-style THR/RBR/DLL/DLH/IER/IIR/LCR/LSR/SCR, baud = PCLK / (16 x divisor), 5-8 data bits, parity / stop bits in the timing, **stop bit 14 PCLK short with divisor >= 3 (anomaly 15000029)**, **TX / RX DMA** (TXI/TXM/TXC/TXCP_UAC0, RXI.., chaining with the common TCB layout [G], DMA status, block-end interrupts), TX to a host hook, RX injection, SRU2 loop-back, interrupts via PICR and DPI. Missing: 9-bit / address mode, packing, break / parity / framing errors |
| TWI | 22, A-248 | P10/P11 IC301, P13/P14 IC251 (AK4951) | **done (this pass), master only** | timing from TWIMITR / TWIDIV (9 bit times per byte + START/STOP), DCNT, MDIR, STOP, RSTART, MEN abort, 2-byte FIFOs, TWIMSTAT (MPROG, ANAK, DNAK, RERR, WERR, BUSBUSY), TWIFIFOSTAT, TWIIRPTL/IMASK -> TWII + DPI_INT4; the bus comes from the SRU2 pin enables; both AK4951 answer at 0x12 with read-back and the datasheet's address roll-over, anything else NAKs. TWIBHD: a write into the full TX FIFO replaces the oldest byte (2026-11-23, `ak4951.md` 2: Icom's codec driver needs it after the NAKed dummy command). Slave mode, clock stretching, arbitration, SCL/SDA overrides not modelled |
| AK4951 codecs (IC251, IC301) | AK | yes | **done (2026-11-23, `ak4951.c`)** | full datasheet model on the board nets (DAX_DET1/2, DAR_MIC1/2, both TWI buses, PDN = FLAG11/12): PDN reset + NAKed dummy command, I2C read/write rules, clock modes and FS vs the board's MCKI/BICK/LRCK, audio formats vs the SPORT's, MIC-Amp / ADC / HPF1, programmable filters (MGR, HPF2, LPF, FIL3, EQ0/GN, EQ1-5 with gains), IVOL / ALC, DVOL / SMUTE ramps, mono, line out / speaker / HP outputs in volts, power-up times, group delays. Board map and the not-modelled list: `ak4951.md`; sharcbm `t_ak_i2c`, `t_ak_adc`, `t_ak_dac`, `t_ak_fmt`. With the host hook the IOP's built-in register file below is unused |
| FIR accelerator | 7 | - | **done (pass 2)**, no timing | float and **32-bit fixed point** (FIR_FXD, FIR_TC signed / unsigned, 80-bit result as 3 words), single rate, **decimation by RATIO + 1** (the model used RATIO; Icom's program uses no rate conversion [C: its three FIRCTL2 values]), **interpolation with zero stuffing**, multi-channel TCB chains, II/OI write-back, ACC0I; runs at once; float rounding modes (FIR_RND), multi-iteration, FIRDMASTAT / FIRMACSTAT dynamics, debug registers not modelled |
| IIR accelerator | 7 | - | **done (pass 2)**, no timing | 1-24 channels x 1-12 TDF-II biquads (coefficients Ak0, Ak1, Bk1, Ak2, Bk2 + states), window W, 32- / 40-bit (double inside), coefficient + state load at enable, IIR_SS state save, IIRDMASTAT, ACC0I; TCB in the FIR's order [G]; runs at once; IIRMACSTAT, rounding modes, debug registers not modelled |
| FFT accelerator | 7 | - | **done (pass 3)**, no timing | complex N-point FFT (N = 2^LOG2VDIM; large FFTs N = 256 x NOVER256 in one step instead of the three-pass vertical / special / horizontal sequence [G]) through the input (CPIFFT) and output (CPOFFT) DMA chains (TCB order as the other validated TCBs [G], circular IB/IL); the first 2N input words after FFT_RST are the twiddle table (HWR 7-8 layout), the transform uses the loaded twiddles (cos / -sin forward, cos / +sin inverse), packed or unpacked input / output; ACC0I at the end. **FFT_RPT (pass 5)**: frame 1 at once as before, then a frame every frame time (HWR 7-20 performance figures: N <= 256: 2N x 2 reads + N log2 N + 2N writes PCLK; N >= 512: 28N + N log2 N + 4 (V + H) PCLK), the input chain restarting at the TCB that gave frame 1's first data word (re-read from memory; the twiddles are not read again) and the output chain at frame 1's CPOFFT, ACC0I per frame; clearing FFT_EN / FFT_START / FFT_RPT or FFT_RST ends it (sharcbm `t_fft_rpt`). Not modelled: FFTMACSTAT, debug mode, COEFFSEL (bit 20 of the chain pointer; the model takes the first 2N words after reset as twiddles), per-chain PCI interrupts, the accelerator's own rounding order (double inside, rounded once), timing of frame 1 |
| MTM (memory-to-memory DMA) | 6, A-65 | - | **done (this pass)** | copy of CMTMR words with the read / write modifiers, MTMDMAxACT while busy (4 cycles per word [G]), MTMI; flush bit RW1S |
| Watchdog | 20, A-112 | WDT_CLKIN/WDTRSTO NC | **done (this pass)** | WDTUNLOCK protection (a locked write expires it), WDTCNT / WDTCURCNT load and service, WDTCTL reads 1 when enabled, internal RC clock (2 MHz typical [G]), expiry -> WDTSTATUS, trip counter, host hook (the board has no WDTRSTO connection; the core is not reset by the model) |
| RTC | 19 | no crystal | regs | stored only: without RTXI/RTXO the oscillator cannot run on the 705 |
| PCG A-D | 15 | - | partial (pass 2) | A/B clock and frame sync from CLKIN / CLKxDIV / FSxDIV (enabled, CLKIN source) clock SPORTs routed to PCG_CLKx_O / PCG_FSx_O; external source, phase, pulse width, bypass dividers and C/D (DPI) not modelled |
| IDP / PDAP | 13 | - | regs | |
| ASRC (SRC0-3) | 12 | - | regs | SRCRAT reset values |
| S/PDIF TX / RX | 14 | - | regs | DIRSTAT reset value |
| PWM (4 groups) | 8 | AMI / DPI balls used by board nets | regs | PWMGCTL enable/disable pairs read back, PWMSTAT read-only; no waveform |
| Shift register | 18 | SR_* NC | regs | |
| Link ports, MLB, DDR2 | - | not on the 21478 | regs | 2146x/2148x blocks: stored only |
| PMCTL / PMCTL1 (PLL, clock gating) | 23, A-7 | CLKIN = 12.288 MHz | **done (pass 2)** for CCLK | CCLK follows PMCTL: fCCLK = 2 PLLM fINPUT / PLLD, INDIV, PLLBP = fINPUT (datasheet p.25); PLLM / INDIV at once, PLLD with DIVEN; the model's cycle counter is a 245.76 MHz time base and a slower CCLK holds the core per instruction (branch stall cycles not scaled, EMUCLK counts time-base cycles [G]); peripheral times in PCLK units follow CCLK. A CCLK above 245.76 MHz is held at it [G-limitation]. Reset: x16 (CLK_CFG = 10). Icom's program reaches 245.76 MHz through the anomaly-15000020 sequence (INDIV + bypass first). PLL lock time and PMCTL1 clock gating not modelled |
| SYSCTL | A-5 | - | partial | IMDW, IRQxEN, TMREXPEN, MSEN, EPDATA (fixed 011 pin map); PWMxEN / FSYNC stored |
| Boot modes | 24 | BOOT_CFG = 000 | partial | SPI slave boot (ROM set-up modelled, kernel real) and the HLE loader; the core leaves reset tCORERST = 4096 CLKIN after RESET (datasheet table 18 p.26, pass 2); SPI master / AMI / no-boot (ROM) not modelled |
| Running reset, RUNRSTCTL | A-13 | RESETOUT NC | regs | |

## 3. What this pass implemented

All in `sharc_iop.c` / `sharc_iop.h` (plus three cold lines in `sharc_core.c`: SOVFI where the
stack flags are set, the timer-expiry hook, and `stop_req`, which ends a core slice when a
peripheral schedules an event inside it; none touches the interpreter's dispatch or the AOT
blocks):
- an event scheduler in core cycles (`due[]`, `next_due`): own-clock SPORT frames, GP timers,
  TWI bytes, UART characters, MTM completion, watchdog expiry, level-IRQ re-sampling; the slice
  bound (`sharc_iop_cycles_to_next_event`) includes it, and a register write that schedules
  something sets `stop_req` so the event is on time to the instruction;
- the SPORT model above, with the DAI SRU decode (`sport_route`); the board streams in
  `sharc.c` are now addressed by DAI net (the Icom slot that uses the pin), so a custom
  firmware may move a SPORT to another pin and the board follows (`ROUTES` in the report with
  `SHARC_IOP_REPORT2=1`);
- GP timers, TWI + AK4951 slaves, UART0, MTM, watchdog, DPI SIC, SRU2 pin levels, IRQ pins,
  TMREXP, PICR software interrupts, IIRAE, SPERRI, read-only / RW1C bits, reset values.
- `sharc.c`: PSVS also drives DPI_P12 (`sharc_iop_psvs`): the DPI interrupt now follows the
  program's SRU2 routing and edge masks (Icom: rising edges only, bit 6) instead of a fixed bit
  on every change; UART0 TX goes to the `sharc` debug log.

Icom's program sees the same thing as before: the busy CPU-link replay and the boot are
bit-identical to main's core + IOP (section 5).

## 4. Bare-metal tests (`--suite sharcbm`)

- `tools/sharc/sasm.py`: a minimal assembler for the 48-bit ISA (type 2/3/5/8/11/12/13/14/15/16/
  17/18/19 forms, IF conditions, labels, `.equ`, `.data/.word`, `.vector`, `.org`, `.entry`) that
  writes the SHT1 load file of `sharc_run --prog`; encodings from the PGR and the core's decoder.
  Test directives: `.check NAME, SLOT, EXPECT[, MASK] @ SOURCE` (the program stores results at DM
  0xC0000 + SLOT), `.checkrange`, `.checktx` (a board net's first words), `.run` (sharc_run
  arguments). There was no usable SHARC assembler for the 2147x (sharc.md section 7).
- `tools/sharc/sharc_run.c`: `--wait` (keep running in IDLE with interrupts enabled), `--feed
  NET:words` (board net input), `--at CYCLE:psvs:L | flag:N:L | pin:N:L | uart:BYTE` (stimulus).
- `tools/sharc/sharc_hw.py --build` assembles `tools/sharc/hwtest/t_*.asm`, runs them on the
  standalone model (same `sharc_core.c` / `sharc_iop.c` as QEMU) and prints `PASS [TAG] ...`
  per check with the cited manual page; `tools/tests/sharc_bm.py` is its `run_all` entry
  (`# q705-test: suites=sharcbm`).

| Test | Checks | What |
|---|---|---|
| t_reset | 26 | appendix-B reset values (PICR, SPI/SPIB, SRU/SRU2, PMCTL straps, UART, SRC, S/PDIF, PWM, timers, SPORT errors), DPI_PIN_STAT with PSVS high, read-only bits (SPERRSTAT, PMCTL CRAT/DIVEN, SPCTL DXS/DERR, UART0LSR) |
| t_sport_core | 13 | SPORT0 -> 1 over SPL: DXS full, TX/RX interrupts on P6I/P3I, 16-bit sign extension, order, underflow DERR -> SPERRCTL / SPERRSTAT / SPERRI, RW1C clears SPEN; PACK (SPORT2 -> 3), LSBF (SPORT4 -> 5) |
| t_sport_board | 6 | SRU: SPORT5A routed to DAI_P03 puts its words on the DFX_TXIF net (I2S 24-bit), SPORT0A from DAI_P01 (DFR_RXIF) right-justified, on the FPGA's BCLK/FRM |
| t_timer | 14 | invalid PWM settings, TMSTAT RW1C / EN-DIS, PWM_OUT measured by WDTH_CAP through SRU2 (period 100, width 30), GPTMR0I/1I on P2I/P10I, DPI_INT5 from MISCB0, DPI_IRPTL read-clear, single pulse, EXT_CLK |
| t_twi | 8 | AK4951 write + read-back on the IC251 bus, MEN self-clear and DCNT, MCOM / MERR, FIFO status, address NAK, no bus routed, transfer time from TWIMITR/TWIDIV |
| t_irq | 9 | IRQ0 falling-edge (one per edge), IRQ1 level (repeats while low, stops when high), PICR software interrupt, IIRAE -> IICDI + IIRA, PC stack full -> SOVFI + PCFL |
| t_mtm_uart_wdt | 19 | MTM copy, ACT bits, index advance, MTMI on P15I; UART loop-back through SRU2 (THRE/TEMT, character time, IIR, DPI_INT2, 7-bit words); watchdog unlock protection, count-down at the RC clock, expiry status, trip counter |
| t_ak_i2c, t_ak_adc, t_ak_dac, t_ak_fmt | 21 + 16 + 14 + 11 | the AK4951 codecs with `sharc_run --ak` (2026-11-23, `ak4951.md` 3) |

Result: **95 / 95 checks pass** (`run_all.py --suite sharcbm`: PASS, 26 s).

## 5. Regression (Icom's program)

- `run_all.py --suite sharc,sharcbm` on this tree (final build): **14 / 14 pass** (determinism:sharc
  and :thread, feat_rtty, rxdsp, sharc_audio, sharc_boot, sharc_scope, sharc_scope_rate (+thread),
  sharc_smeter_cal, sharc_wfm, txdsp, versions, sharc_bm). `resetpwr` and `resetpwr bat` with
  `RZA1H_IFDSP=sharc` (the PSVS / power-off path through the new DPI interrupt logic): 13/13, 8/8.
- Standalone, against main's core **and IOP** (busy CPU-link replay 1.2 G cycles with a tone,
  and the boot): STATEHASH, every stream and every core register identical. The only report
  differences: PMCTL's final value carries the CRAT strap bits (0x00020014 instead of
  0x00000014: the program read-modifies it; CRAT is read-only). The
  AK4951 register writes of the program are the same 29 writes, in the same order, with the new
  timed TWI (the program's fixed delays are long enough).
- `ref_check.sh` against main's core (9808d88): **busy and boot identical**. With main's IOP as the
  reference too: identical except the PMCTL line above. (`sharc_run --cpu` now runs its CPU
  model's frames exactly at their cycle, so the log no longer depends on where slices end.)
- `rc_fuzz.sh`: seeds 1-300 with regions and 301-400 per block (`SHARC_AOT_NOREGION=1`): all ok.
- Speed: standalone busy replay min-of-3 3.92 s vs 4.06 s for main's core + IOP (same runner,
  interleaved); QEMU thread mode (`sharc_speed.py 1 30`, unpaced, load 10-16, interleaved with
  the shared tree's current binary): 0.92x / 0.83x vs 0.90x / 0.87x real time, run cpu 90 / 97 %
  vs 91 / 95 %: no measurable change.

## 6. Check against the ADSP-21478 data sheet (pass 2)

| Item | Data sheet | Model | Action |
|---|---|---|---|
| Part | IC202 = ADSP-21478BBCZ (SM p.81): ordering guide p.73: -2A = 266 MHz, 3 Mbit SRAM, 196-ball CSP_BGA, -40..+125 C | CCLK 245.76 MHz | within tCCLK >= 3.75 ns (table 19 p.27) |
| Internal memory | table 4 p.7 (3 Mbit): see the memory row in 2.1 | SRAM / ROM / reserved per table 4 | **fixed in pass 4** (reserved and ROM: writes ignored, reads 0, no interrupt) |
| ROM | table 2 p.3: 4 Mbit ROM on the 21478 (reserved space in table 4) | no ROM image | unchanged (no image; the boot ROM is modelled) |
| CLK_CFG | p.19: 00 = 8:1, 01 = 32:1, 10 = 16:1; PLLD = 2 at reset (p.25) | PMCTL reset PLLM 16, PLLD 2, CRAT 10; CCLK 196.6 MHz until the program programs the PLL | **fixed in pass 2**: CCLK follows PMCTL (was a fixed 245.76 MHz) |
| PLL limits | fVCO 200-600 MHz, CLKIN x PLLM <= fVCO max / 2 without INDIV (p.25, table 19) | 705: fVCO = 2 x 20 x 12.288 = 491.5 MHz | no check modelled (an out-of-range setting just runs) [G] |
| Reset | tCORERST = 4096 tCK + 2 tCCLK after RESET (table 18 p.26) | the core started at DRESD + W | **fixed in pass 2** (sharc.c: + 333 us) |
| Boot modes | table 10 p.13: 000 SPI slave, 001 SPI master, 010 AMI 8-bit, 011 no boot (ROM) | 000 modelled | 001/010/011 not modelled (straps fixed at 000 on the 705) |
| Pins | table 11 p.16-21, table 62 p.70 (ball map) | matches SM p.81 (section 1) | FLAG0-3, WDT_CLKIN/WDTRSTO, RTXI/RTXO, SR_*, DAI P15-18, DPI P09 not connected on the 705 |
| SPORT timing | table 33 p.39: SCLK >= 4 tPCLK (CLKDIV >= 1) | SCLK = PCLK / (4 (CLKDIV + 1)) | consistent; CLKDIV = 0 treated as 1 |
| SPI timing | table 49 p.54: tSPICLKM >= 8 tPCLK | master SCK = PCLK / (4 BAUDR) | **fixed in pass 2**: BAUDR < 2 runs at BAUDR 2; transfers now take their time |
| TWI / UART | no data-sheet timing table beyond the HWR formulas | HWR formulas | - |
| Watchdog | table 26 p.33: RC oscillator; WDT_CLKIN "pull low when not used" (p.17) | internal RC 2 MHz typ. | unchanged; on the 705 WDT_CLKIN is not connected |

## 7. Silicon anomalies (anomaly list NR004019I rev I, all 18)

The board's silicon revision is not known (Icom's program never reads REVPID / ROMID; the parts
are marked -x.x on the package). The model reports revision 0.2 (REVPID PROCID 0111 SIREV 0000,
ROMID 0001), the current revision. Status per anomaly:

| No. | ID | Title | Revs | 705 | Status |
|---|---|---|---|---|---|
| 1 | 15000002 | Incorrect popping of stacks exiting IRQx / timer interrupts with (DB) | all | IRQ balls NC; the core timer is usable | **modelled (pass 4)**, one fixed outcome (the list does not say what is left): RTI (DB) and JUMP (CI) (DB) leaving an ISR that pushed the status (IRQ0-2, TMZHI, TMZLI) do not pop it; ASTATx / ASTATy / MODE1 keep the ISR's values and the entry stays (SSEM clear; repeated it reaches SSOV / SOVFI), so firmware without the workaround fails visibly. Branch paths only. sharcbm `t_anom` |
| 2 | 15000003 | IOP register access right after an external memory access | all | no external memory | not applicable |
| 3 | 15000004 | Two-cycle effect latency of system registers for external data accesses | all | no external memory | not applicable |
| 4 | 15000005 | Loads of LCNTR / CURLCNTR / LADDR from memory fail on a DMA block conflict | all | any DMA (SPORT, SPI) | **modelled (pass 5)**, one fixed outcome for "may fail": the DMA moves its words at IOP events between instructions at core cycle t (`sharc_dma_read32` / `_write32` record t per block and for any address); the instruction that starts at t shares that cycle. A load of LCNTR / CURLCNTR / LADDR (ureg_load) from a block DMA accessed in its cycle reads memory but does not write the register; from an IOP register (no block) it fails when any DMA access happened in that cycle [G]. The workaround (load a data register, then the loop register) never fails. Translated blocks run the same handler (no template loads a loop register) with c->cycles exact at the step. Icom's program: no such conflict in the replay or the boot [C: counter 0]. sharcbm `t_anom2` |
| 5 | 15000010 | Enhanced MODIFY / BITREV results not usable in the next instruction | all | yes | **modelled for type 7** (pass 4) **and for Ia = BITREV(Ib, data32)** (pass 5: the list names BITREV, and the only enhanced BITREV of the 214xx is that type 19 form, PGR 6-14; handler x_t19e, same latch; Icom's program has none followed by a transfer of Ia [C: replay identical]; the type 19 MODIFY stays excluded for the reason below, so the choice for BITREV rests on the list's wording against Icom's evidence for the sibling form [G]): after Ia = MODIFY(Ib, Mc) with Ia != Ib, the next instruction's ureg reads of Ia (stores, register transfers: the anomaly's "INSTR3: <memory load \| register load> = Ia") get the old Ia; as an address Ia is forwarded. A write to Ia by that instruction wins; an interrupt taken first writes Ia. Not for the type 19 immediate forms (MODIFY / BITREV (Ib, data32)): Icom's program does "I4 = MODIFY(I6, imm); R = I4" (VISA, ~1600 times per 60 M cycles of the replay) and its version replies come out wrong with the anomaly applied there, while the radio works [C]. Cost: decode picks a cold handler (x_t7e) for Ia != Ib; the latch sets irq_dirty and the next instruction runs through sharc_core_step / exec() with sharc_get_ureg returning the old value. Translated blocks inline it only when the next instruction of the block cannot read Ia as transfer data (generator `rc_reads_i`). sharcbm `t_anom` |
| 6 | 15000012 | External-FLAG conditions with DAG post-modify | all | FLAGx_IN conditions on the AMI flags (PSVS on FLAG0) | not modelled (core) |
| 7 | 15000014 | MediaLB DMA needs a special PLL sequence | all, 21478W only | no MLB on the 21478BBCZ | not applicable |
| 8 | 15000016 | PM access instruction corruption from the conflict cache | 0.0, 0.1 | rev 0.2 assumed | not applicable to 0.2 (the cache is not modelled) |
| 9 | 15000018 | SPORT DMA failures with grouped SPORTs on internal and external memory | all | no external memory | not applicable |
| 10 | 15000019 | Wrong REVPID / ROMID values | 0.1 | - | not applicable to 0.2; REVPID / ROMID as for 0.2 (pass 2) |
| 11 | 15000020 | Documented PLL programming sequence insufficient | all | yes: Icom's program uses the workaround sequence (INDIV + PLLBP first, seen in the PMCTL writes) | not modelled: the failure is intermittent and depends on internal clock alignment; any sequence takes effect |
| 12 | 15000021 | Core timer stays halted after an emulator halt before IDLE | all | JTAG only | not applicable (no emulator) |
| 13 | 15000023 | VISA three-column DM accesses after DAG2 indirect delayed branches | all | yes | **modelled (pass 5)**, one fixed outcome [G] (the list leaves open the address relationship that decides it and what a failed access does; this choice makes code without the workaround fail visibly): when a VISA JUMP / CALL (Md, Ic) (DB) is taken, every three-column DM-bus access of its first slot fails, a load leaving its register unchanged (RFRAME: I7 = I6 still happens, I6 is kept), a store leaving memory unchanged. Three-column: a 32-bit normal-word access to a block with its IMDW bit (40-bit, scenarios 1 and 3) or a PX move to normal-word memory (48-bit, scenario 2). Not affected: the PM bus (workaround 4), the second slot (workaround 1), a not-taken branch [G], ISA code, PC-relative branches, IOP / external accesses. Mechanism: the branch (x_t9 / exec) arms `a23_pend` when the slot can make such an access (IMDW set, or a PX move form: `SharcDec.pxm`); the run loop / a translated block (x_t9 is never a template) then steps, and the step runs the slot through exec() with the failing accesses (the access decoder with the bus, `acc_scan`) refused in ureg_load / ureg_store_val / RFRAME / type 16. Icom's C returns (`jump (m14,i12) (db); rframe`) run with IMDW clear: no failure [C: counter 0]. sharcbm `t_anom2` |
| 14 | 15000024 | Writes to internal VISA code space may corrupt VISA instructions | all | yes (Icom's program patches its own stubs) | **modelled (pass 5)**: per block a two-deep FIFO of the core / DMA writes; a VISA fetch (decode, block verification, access decoder) of a parcel a pending write covers reads the committed word; a write commits when two newer writes to its block push it out (workaround 1) or after two cycles without a fetch, data or DMA access to its block (workaround 2; an instruction accesses its fetch block in all its cycles, branch stalls included [G]); the commit invalidates the decodes of those parcels. ISA fetches check the FIFO. Tracking starts at a write into a 64-parcel chunk holding decoded VISA code: lazy while the core runs in the written block (only that block's writes count; leaving the block or IDLE switches to full), full (stepped, every write pushed) otherwise; it ends when no pending write touches such a chunk. Not modelled: memory never fetched as VISA before, fetched for the first time while its write is pending (its old words would have to be saved on every data write). Debugger and loader writes are committed at once. Icom's program arms it once at boot (a 48-bit write to 0x1315D8 at cycle 7.18 M; lazy until an IDLE 1.55 M cycles later) and never fetches stale words [C: counter 0]. sharcbm `t_anom2` |
| 15 | 15000028 | Type-1a write failure with an external memory read | all | no external memory | not applicable |
| 16 | 15000029 | UART stop bit 14 PCLK short for divisors >= 3 | all | UART usable through SRU2 | **modelled** (pass 2), sharcbm t_clock_spi_uart |
| 17 | 15000031 | Emulation data breakpoints in external memory | all | - | not applicable |
| 18 | 15000033 | Conditional external memory access with the bit FIFO flag | all | no external memory | not applicable |

Pass 4 modelled 15000002 and 15000010 (type 7); pass 5 (section 13) 15000005, 15000023, 15000024 and the enhanced BITREV of 15000010. 15000012 (external FLAG conditions with DAG post-modify) stays unmodelled: the list says only that INSTR2 may see a wrong Ia ("either Ia or Ia+Mb"), not which one, and it depends on when the asynchronous FLAG input changes against the missing stall; a fixed choice is user-visible on the FLAG0-3_IN conditions (FLAG0 = PSVS through the AMI pins on the 705), so it is left for a decision.

## 8. Pass 2 tests and regression

New sharcbm programs: `t_clock_spi_uart` (REVPID / ROMID, CCLK per FRM frame at the reset
clock, at PLLM 20 and in bypass, DAI_INT22 from FRM -> DAILI, SPI master timing and MISO,
SPIB master, UART stop-bit anomaly, UART TX/RX DMA, SPI slave transmit / TUNF / ROVF / GM),
`t_sport2` (mu-law and A-law, DIFS = 0, FSERR, PCG A as SPORT6's frame clock), `t_acc` (FIR
decimation by RATIO + 1, interpolation, fixed point 80-bit result, IIR biquad and IIR_SS). The
older programs now set PMCTL to the 705's 245.76 MHz first (the reset clock is x16).

Results (final pass-2 build):
- sharcbm: **138 / 138 checks** (10 programs); `run_all.py --suite sharc,sharcbm`: **14 / 14 pass**
  (13 sharc incl. determinism:sharc and :thread, + sharc_bm). An intermediate build that applied
  the slow-clock hold once per run failed determinism:thread (the state at a cycle depended on
  where the DSP thread cut its runs); the hold is now applied after every instruction while CCLK
  is below 245.76 MHz (only during Icom's PLL start-up, about 1 ms), and `sharc_run --jitter`
  gives the same state hash for every cut pattern.
- `ref_check.sh` against main's core (c426f5c): busy and boot **identical**. Against main's core
  **and** pass-1 IOP the runs differ by design: the program now starts at the strap clock (x16)
  and goes through its PLL bypass phases at 6.1 / 12.3 / 98.3 MHz before 245.76 MHz, and its
  core SPI transfers take their SPIBAUD time (it polls SPISTAT 49 instead of 4 times during the
  region-2 reads). The busy replay reaches the same version replies and the same stream levels.
  The prefetch of SPORT DMA words was not added (it would move Icom's TX words by up to two slots).
- `rc_fuzz.sh` seeds 1-200 (regions): all ok (the core is unchanged).
- Speed: standalone busy replay, interleaved, min of 3: 4.99 s vs 5.16 s for main's IOP (no
  regression); QEMU thread mode at load 18-21 against the shared tree's binary (same core,
  pass-1 IOP): 0.69x / 0.66x vs 0.73x / 0.70x real time, run cpu 120 / 124 % vs 115 / 118 %:
  within this host's spread at that load, to be re-measured on a quieter host.

### Pass 3 (FFT accelerator, SPI mode fault, speed)

- New sharcbm programs: `t_fft` (generated by `tools/sharc/hwtest/fft_ref.py` in the container: a
  Python reference DFT of two 16-point inputs, packed and unpacked, 24 output words checked within
  1e-5) and `t_spi_modf` (5 checks). sharcbm **167 / 167**; `--suite sharc,sharcbm` **14 / 14**;
  ref_check against main's core identical (busy and boot).
- QEMU thread-mode speed, sharc-chip2 against its base c426f5c (both built in this tree, only
  sharc_iop.c/.h and sharc.c differ), `sharc_speed.py 1 30`, interleaved, 3 rounds each, started
  once the host load fell below 12 (load 11.6-13.4 during the runs): base 0.95 / 0.87 / 0.83x,
  run cpu 89.9 / 95.2 / 96.1 % (mean 93.7 %); sharc-chip2 0.86 / 0.85 / 0.90x, run cpu 92.8 /
  98.9 / 93.3 % (mean 95.0 %). The difference (1.3 points) is inside each build's own spread
  (6 points). An earlier attempt with `--cpus 6` at load 25-27 swung by 30 points and was
  discarded. At 245.76 MHz the new code adds no per-instruction work: the slow-clock hold is one
  compare per run (`cclk_hz != core_hz`) in `sharc_iop_tick` and in the slice bound, and the SPI
  timing only acts while a transfer is in flight (Icom: the region-2 reads at start-up).

### Pass 4 (memory map, FP exception interrupts, U64MAE, core anomalies)

- What changed: the 21478 memory map (2.1 memory row), FIXI / FLTOI / FLTUI / FLTII and the
  float-multiply MVS fix (2.1), U64MAE (2.1 IICDI row), anomalies 15000002 and 15000010 for
  type 7 (section 7). The hot paths have no new test: reserved / ROM writes leave the fast path
  at the existing codemap test, sticky bits are tested only where a computation sets one, the
  anomaly latch sits in a decode-selected cold handler, and the AOT gate is in
  `aot_lookup_verify` (decode time).
- New sharcbm programs: `t_mem` (18 checks), `t_fpx` (17), `t_anom` (16): **218 / 218**.
  `sasm.py` gained `(LW)` moves, `Id = MODIFY / BITREV(Is, ..)`, `Id = MODIFY(Is, Mb)`, `.op` (raw
  word) and `.half` (16-bit parcels).
- `run_all.py --suite sharc,sharcbm`: **14 / 14** (determinism:sharc and :thread included). `--suite quick`: 10 / 11 in the run next to the fuzzer, `pinmap` (RZ/A1H PPR5 read-back, no DSP) failed once and passed 58 / 58 on its own with this build and with main. `rc_fuzz.sh` seeds 1-1000: all ok.
- `ref_check.sh` against main ac63976: every stream line of the busy replay and the boot is
  identical; the final dump differs only in STKYX (a float multiply overflow now sets MVS instead
  of MOS: 0x363 -> 0x3a3) and IRPTL (FLTOI / FLTUI / FLTII latched while masked: + 0x07000000),
  and so the STATEHASH. With the anomaly 15000010 applied to the type 19 immediate forms too, the
  busy replay's version replies went wrong (Icom's code reads back an I register right after an immediate-form MODIFY), which is why
  that form is left out.
- `sharc_aot.inc` is not regenerated: its blocks only match Icom's program, whose type 7
  Ia != Ib MODIFYs are never followed by a transfer of Ia (ref_check identical); the generator
  applies the new rules (`rc_reads_i`, `x_t7e`) to blocks it makes from now on, which `rc_fuzz`
  exercises.
- Speed, `rt_ab.sh` (RX carrier, scope on, 8 screendumps/s, 60 virtual s), main ac63976 against
  this branch, interleaved, 5 pairs at host load 4-9: real time main 1.120 / 1.045 / 1.050 /
  1.149 / 1.167x (mean 1.106), branch 1.126 / 1.039 / 1.069 / 1.154 / 1.161x (mean 1.110); DSP
  run cpu main 76.7 / 79.0 / 78.8 / 75.8 / 73.5 % (mean 76.8), branch 77.2 / 80.7 / 78.4 / 74.6
  / 74.8 % (mean 77.1): within the 1 % budget and the per-pair spread.

## 9. Left to do

1. (done in pass 4: the memory map follows data sheet table 4.)
2. Core anomaly 15000012 (needs a decision on the value INSTR2 sees, section 7). Done: 15000002,
   15000010 (type 7, pass 4; enhanced BITREV, pass 5), 15000005, 15000023, 15000024 (pass 5),
   FIXI / FLTOI / FLTUI / FLTII and U64MAE (pass 4).
3. SPORT: premature external FS errors, per-channel companding in TDM, DMA prefetch (only with a
   new validation of Icom's program).
4. SPIB master DMA; UART 9-bit / packing / line errors; PCG C/D, phase and external
   sources; DAI SIC sources other than frame signals; FIR/IIR rounding modes and timing; PLL lock
   time and PMCTL1 clock gating.
5. FFT: the large-FFT three-pass sequence with its intermediate buffers, COEFFSEL coefficient TCBs,
   per-chain PCI interrupts, frame-1 timing (FFT_RPT done in pass 5).
6. Float: 40-bit extended precision, TRUNC rounding of float adds (no change needed for underflow
   flags since pass 5).

## 10. Debugger and custom firmware (2026-11-23)

The emulator has a DSP debugger (QOM `/machine/dspdbg`, `sharc.c`; `sharc_core_run_dbg` and the
effective-address decoder `sharc_core_accesses` in `sharc_core.c`) and the live page a panel for
it; `tools/sharc/examples` has a boot kernel and two programs that run with the stock main
firmware. Both are described in docs/CUSTOM_DSP.md. Emulation halt is not on the chip list above:
the model stops the core and keeps the IOP and its DMA running [G: the HWR's emulation chapter
was not available]; the core timer stops (consistent with anomaly 15000021's description).

## 11. Speed in the D-STAR scenario (2026-11-24)

Goal: Icom's IF-DSP program faster than real time in `tools/sharc/rt_speed.sh ... dv` (145.5 MHz
DV, a D-STAR station calling 9 s in every 10 s, scope on, 8 screendumps/s, 30 virtual s), with
the C5517 DV-DSP thread too (`RZA1H_DVDSP=c55 RZA1H_C55_THREAD=1`), target >= 1.05x on a quiet
host with rx not slower. Start (local main 0ee0d7d, load 5.1-5.6): dv 0.915x with the C55x,
0.95x SHARC only; rx 1.10x / 1.13x. **Result: not reached.** dv SHARC only is now 0.92-0.97x
(+0.02-0.05x), see the table at the end.

### What the profile showed

- **"refused (budget)" is not a lever.** The aot counters in the sharcstat report are cumulative
  since boot (the 4.3 M were over ~58 s): ~80 k refusals per virtual second, each one block run
  by the interpreter near the end of a run, against 7.8 M block entries/s.
- **The DV code ran interpreted.** sharc_aot.inc came from the replay and an rx QEMU profile, so
  in dv 66 M of 181 M SHARC instructions per virtual second were interpreted (rx: 50 M of 172 M).
  The D-STAR receive code is a flat tail: 10.3 % of the dv executions, <= 0.03 % per PC
  (`prof_qemu.py OUT 60 dv`, compared with an rx profile).
- **Where the DSP thread's time goes** (perf in a container: image rza1h-dev + linux-tools,
  `--cap-add PERFMON`, cycles; dv, old blocks, load ~10): run loop / interpreter 30 %, core
  helpers called from both engines (cfn_*, do_branch, exec, moves, DAGs) 22 %, register-cached
  regions 20 % (+ wrappers 2.5 %, handler blocks 2.2 %), the thread's spins at its limit 16 %,
  IOP / board 5 %.
- **The cost is instructions, not stalls.** `perf stat` on the standalone busy replay (blocks
  on): IPC 2.9, 68 host instructions per SHARC instruction (115 with SHARC_AOT_OFF=1), few iTLB /
  dTLB misses. The interpreted tail is mostly moves (type 15 / 14 / 5 / 3c, compiled-C frame code
  of the ISRs) at ~74 host instructions each including the dispatch. A translated region entry
  costs ~120-150 host instructions (wrapper, ~50 register loads / spills, switch, write-back);
  at 10.8 M entries/s that is roughly an eighth of the thread.
- **More coverage of the tail does not help** (standalone replay, interleaved min of 3: base
  3.67 s, 0.75 / 0.80 / 0.85 / 0.90 / 0.95 of the merged profile 3.78 / 3.69 / 3.64 / 3.75 /
  3.61 s, 69 -> 87 % of the instructions in blocks): a translated cold instruction costs about
  what the interpreter costs. The gain in dv is the DV path's own loops.
- **Sync structure** (new sharcstat line "DSP spins", dv, quiet host): the CPU waits ~0.30 s per
  virtual s (pin reads 4,400/s ~45 us behind, link rendezvous 12,000/s ~11 us behind), while the
  DSP thread spins ~0.11 s per virtual s at its limit (25 k short spins of ~3.5 us at the limit, 11 k
  of ~2.4 us after a rendezvous). The two threads alternate: the program's ISR / FFT bursts are
  longer than the 50 us lead W lets the DSP bank, and W is part of the guest-visible model. So
  the ratio follows the DSP's run cpu: rx at ~78 % gives ~1.10x, dv at ~90 % ~0.95x; 1.05x in dv
  needs ~82 %.

### What changed

- `sharc_aot.inc` regenerated: `aot_gen.sh 0.85` with QEMU profiles of rx and dv
  (`prof_qemu.py` has a `dv` scenario now), each x4 against the replay: 691 blocks, 617
  register-cached, 132 regions, 3237 instructions. In QEMU dv the interpreted instructions fall
  from 66 M to 40 M per virtual s, the DSP's run cpu by ~4-6 points. `ref_check`-style comparison
  (standalone busy replay 1.2 G cycles + boot, blocks against the interpreter only): identical.
- New exactness check over the DV path: `determinism:dvaot` (suite sharc) boots inline, sends
  145.5 MHz / DV by CI-V on USB at fixed virtual times (usb0 QOM property `civ-a`), puts a
  D-STAR station on the dial and compares the guest state every 20 ms over 28 s with the blocks
  against `SHARC_AOT_OFF=1`.
- Tools: `sharc_run --tailmix --prof-in P` (the interpreted mix of a QEMU profile), generator
  region limits from the environment (SHARC_AOT_RCGAP / _RCINSNS / _RCMEMB), sharcstat "DSP
  spins" and "core slices".

### Tried and not kept

| Idea | Result |
|---|---|
| Publish timer `RZA1H_SHARC_PUB_NS` 10 / 25 us | 0.858 / 0.879x against 0.860x; pin reads still ~40 us behind |
| QEMU's hardening flags off for sharc_core.c (pragma, as c55x_core.c) | standalone 3.50 s against 3.48 s (QEMU flags) and 3.45 s (plain): nothing |
| Larger regions (gap 0x400 / 2000 insns / 128 members, and 0x8000 / 4000 / 256) | entries 43.1 -> 42.6 M, replay 3.47 -> 3.67 / 3.72 s: slower |
| CPU leaves its wait when `sh.core.cycles` passed c (not only pos_cyc at the slice end) | 0.895x against 0.946x: the CPU's spin reads take the cache line the core writes every instruction; DSP run cpu 91.5 -> 97.8 % |
| Cache-line separation of `sh.running` / the sync words / the event ring indices | not measured (the host's load went to 35), not kept |
| Denormal floats on the host | Zen 5 has no assist penalty (13 cycles per dependent mul-add with denormal results) |

### Speed (rt_speed.sh, 30 virtual s, interleaved A/B: real-time ratio, DSP run cpu)

base = 0ee0d7d's blocks, new = this branch (otherwise the same code). The host's load from other
services moved between 3.8 and 8 during these runs (and to 35 later), so the pairs are
interleaved and the load is given per row.

| scenario | base | new | load |
|---|---|---|---|
| dv, SHARC only | 0.890x / 0.897x (run cpu 95.2 / 94.5 %) | 0.918x / 0.914x (93.6 / 92.4 %) | 7.2-7.9 |
| dv, SHARC only | 0.907x / 0.907x (95.7 / 95.0 %) | 0.908x / 0.962x (93.7 / 89.8 %) | 5.7-6.7 |
| dv, SHARC only, single run | - | 0.970x (89.2 %) | 3.8 |
| dv, SHARC + C55x threads | 0.892x / 0.832x (92.3 / 99.0 %) | 0.852x / 0.879x (93.7 / 94.2 %) | 7.3-8.2 |
| rx, SHARC only | 1.031x / 1.061x (80.5 / 80.0 %) | 1.070x / 1.115x (79.3 / 76.7 %) | 6.0-7.4 |
| rx, SHARC + C55x threads | 1.049x / 1.091x (79.1 / 77.8 %) | 1.085x / 1.093x (79.0 / 77.7 %) | 5.5-7.3 |

The dv gain is +0.02-0.05x with SHARC only. With the C55x thread the two pairs disagree (load
7-8, the C55x thread is a third busy core), so no change can be claimed there. rx is not slower.

### Checks

- Standalone, blocks against the interpreter only (busy CPU-link replay 1.2 G cycles with a tone,
  and the boot): identical (24,389 and 137 output lines).
- `rc_fuzz.sh 1 200`: 200 / 200 ok.
- `run_remote.sh --suite quick,sharc,sharcbm,c55 -j 4` on this branch's build (load 5-35 from
  other jobs): **46 / 46 PASS**, among them determinism:sharc / :thread / :c55 / :c55thread /
  :c55cross and the new :dvaot (1400 samples identical; in its run A the DSP's instruction rate
  steps from 163 M to 173.5 M per virtual s at the DV switch, so the comparison covers the DV
  code), sharc_bm 302 / 302 checks, the c55 suite (c55_bm, c55_periph 79 / 79, dv12, dv_rxcall,
  reg, t_dvdata, dv_c55_boot, versions in both thread modes).

### Open

- dv >= 1.05x needs the DSP's run cpu at ~82 % (now ~90 %). What is left is per-instruction
  work: the interpreted ISR frame code (~22 % of the instructions, as expensive translated as
  interpreted), block entry / exit (~120-150 host instructions per entry, 10.8 M entries per
  virtual s), and the flag / float semantics of the hot loops. The next steps are engine work:
  cheaper region entry (load only the registers the entered member uses, write back only those
  it changed), lazy ASTAT flags, and an interpreter path for the frame moves without the generic
  ureg switch.
- The CPU <-> DSP lockstep loses ~0.3 s per virtual s on the CPU side even in rx, where the DSP
  is faster than real time: the DSP may lead by W = 50 us only, and the program's bursts are
  longer. W is guest-visible (the link latency); changing it needs the full suite.
- The cache-line separation (table above) is not measured.


## 12. Speed in the D-STAR scenario, round 2 (2026-11-24)

Goal: cut the SHARC model's host CPU in `rt_speed.sh ... dv` by >= 8-10 % so that dv with the
SHARC and C5517 threads reaches >= 1.05x, guest-visible behaviour bit-exact. Start: local main
fd77358 (section 11). **Result: the SHARC thread's work in dv fell by 17.8 %** (run cpu ~92 % ->
~72 %), dv SHARC only 0.94-0.96x -> 1.10-1.14x, rx 1.09-1.11x -> 1.24-1.30x. **dv with the C5517
thread too: 0.91x -> 1.00-1.01x, not the 1.05x**: there the SHARC is no longer the limit (its run
cpu is ~73 %, it spins ~0.19 s per virtual s waiting at its lead limit; the CPU, the C5517 and the
SHARC threads all show 98 % of wall). The C5517 stays opt-in (no default change).

### Measuring

- Work metric (load-independent): `perf record -e instructions:u -c 1000003` on the whole QEMU
  run of `rt_speed.py 1 dv 30` (same boot and script for every binary), the samples of the
  `sharc-ifdsp` thread outside `sh_thread_fn` (its spins). Run-to-run spread of the same binary:
  0.03 %. Per-region and per-class comparisons from the same data (`aot_g_N` + its wrappers).
- Where the time went at the start (dv, that metric): run loop / interpreter 23 %, other code
  (helpers, IOP, codec, sync) 30 %, regions 42 %, handler blocks 5 %. An `SHARC_IPROF` build (new, see below) showed
  what ran outside the blocks in dv: 79 % outside any block (cold, flat code: functions of 100-400
  PCs executed ~13 k times per virtual s each, ISR frame moves), 20 % in blocks entered in the
  delay slots of returns (`JUMP (M14, I12) (DB); RFRAME; NOP`: such a block declines and the
  interpreter runs the slots; 195 M declines over the run).
- Earlier finding re-checked: "more coverage does not help" was measured on the standalone
  replay, which does not run the DV code. In QEMU dv more coverage helps once a region entry is
  cheap (below).

### What changed (commit f933bf0)

| change | dv work | note |
|---|---|---|
| guards and memory paths: templates use `rc_nw_read` / `rc_nw_write` (no IMDW / watch tests; the region guards require IMDW == 0, which changes only at a run's start, and no watch); a member reached from a templates-only member checks only loop end, budget and validity (`g_lite`); interpreter: `c->idle` tested only after the generic handler | -2.8 % | standalone -3.9 % |
| **direct regions**: the region works on `c->r`, `c->i`, `c->m`, ASTAT / STKY in place (macros), no register load at entry and no write-back at exit (`rc_direct`) | -2.8 % more | at 0.85 |
| coverage 0.85 -> 0.995 of the rx + dv profiles (1230 blocks, 1147 register-cached, 218 regions) | -9.0 % more | 0.95: -5.2 %, 0.98: -2.7 % more, 0.995: -1.1 % more, 0.999: same as 0.995 (all direct, without the rows below) |
| RFRAME template; interpreter RFRAME / type 16 on the normal-word fast path; JUMP (DB) blocks with memory moves in their slots (a slot handed to the interpreter or stopped by a write into code first publishes the pending branch: `g_jb` / `g_jo`) | -3.2 % more (with the next row) | 44 more register-cached blocks at 0.98; RFRAME and the interpreter paths were already in the coverage steps |
| the hot loops keep the register-cached form (`tools/sharc/aot_locals.txt`: 4 regions incl. the FIR loop 128842..12885b, ~12 % of the thread) | (in the row above) | ~1 % better there than direct (per-region samples, cover 0.98) |
| float fast paths test their results with the inputs' predicate (`f_plain_in`) | ~0 | kept: one predicate |

Numbers of the steps (dv work, k samples): base 640.6; guards 622.6; + direct 604.8 (0.85);
direct 0.95 571.8; direct 0.98 554.4; direct 0.995 547.4; final (0.995, locals list, DB memory
slots) 526.6 = -17.8 %. Per class base -> final: run loop 147.9 -> 76.6, handler blocks 31.7 ->
11.6, other code 191.0 -> 167.0, regions 269.7 -> 271.5 (covering far more code at the same cost).

### Tried and not kept

| Idea | Result |
|---|---|
| Delay-slot entries of regions (`g_slots`: a member entered with `db_slots == 2` runs its two slots and the branch, from its wrapper or after a member ending in RTS / JUMP (DB) handler step) | +1.1 % work in dv (0.95: 571.2 against 565.1 k); left in the generator behind `SHARC_AOT_SLOTS=1` (fuzz-tested), off |
| All regions register-cached at 0.98 | 560.8 k against 554.4 k all direct |
| Lazy ASTAT, cheaper float classification | not done: the float-class tests are ~35 % of the FIR loop, but lazy flags save only the ASTAT merge (~4 of ~20 host instructions per float op) and the input / result tests are needed for exactness without DAZ / FTZ; DAZ / FTZ for the thread would change the codec / IOP models' float results in the same thread |

### Speed (rt_speed.sh, 30 virtual s, interleaved, load given per run)

| scenario | base (fd77358) | new | load |
|---|---|---|---|
| dv, SHARC only | 0.958x / 0.940x (run cpu 90.8 / 92.1 %) | 1.140x / 1.105x (71.5 / 71.8 %) | 5.7-8.0 |
| dv, SHARC + C5517 threads | 0.913x / 0.906x (91.0 / 90.8 %) | 1.013x / 1.004x (72.9 / 73.7 %) | 6.0-6.2 |
| rx, SHARC only | 1.085x / 1.106x (78.2 / 77.2 %) | 1.295x / 1.244x (60.3 / 61.9 %) | 5.6-5.9 |

perf runs (dv, work metric) at load ~5: base 0.902x / 94.3 %, final 1.090x / 72.9 %.

### Exactness

- Standalone (busy CPU-link replay 1.2 G cycles with tone and scope, and the boot): blocks
  identical to the interpreter (`SHARC_AOT_OFF=1`, same binary; 24,406 and 135 lines) and to the
  previous blocks' output, for 0.95 / 0.98 / 0.995 / 0.999 variants.
- `rc_fuzz.sh` was vacuous: since the slow-CCLK model the IOP holds the core per instruction at
  the reset PLL setting, so no fuzz program had entered a block ("no blocks" for every seed, also
  in section 11's run). The programs now set PLLM 20 first; every seed runs blocks. New in the
  programs: CALL (DB) to a subroutine ending in RTS (DB), and sometimes a DAG register on the
  short-word alias of the buffer (templates hand those accesses to the interpreter, also in delay
  slots). Seeds 1-1000: all ok with direct regions and with `SHARC_AOT_DIRECT=none`. Mutation
  check: dropping the slot-1 / slot-2 branch publication is caught (seeds 1-200 / 215, 254, 429,
  439).
- `run_remote.sh --suite quick,sharc,sharcbm,c55 -j 4` on f933bf0's build (load 6-9): **46 / 46
  PASS**, among them determinism :sharc / :thread / :dvaot (1400 samples identical, blocks against
  `SHARC_AOT_OFF=1`) / :c55 / :c55thread / :c55cross, sharc_bm 302 checks, c55_periph 79 / 79,
  c55_bm 10 / 10, dv12 / dv_rxcall / reg / t_dvdata / versions in both C5517 thread modes.

### Tools

- `SHARC_IPROF` (compile-time): per-PC counts of what runs outside the blocks (fast path, budget
  refusals, declines, slow path), written at exit to `$SHARC_IPROF_OUT`.
- Generator: `SHARC_AOT_DIRECT=all|none|ids`, `SHARC_AOT_LOCALS=file` (aot_gen.sh passes
  `tools/sharc/aot_locals.txt`), `SHARC_AOT_SLOTS=1`, `SHARC_AOT_DJMEMOLD=1` (old slot rule).

### Open

- dv with the C5517 thread: ~1.0x with all three threads at 98 % of wall; the SHARC waits at its
  lead limit. The next lever is the C5517 thread or the three-way lockstep, not the SHARC.
- The FIR loop 128842..12885b (~12 % of the SHARC thread) is float-flag work; lazy ASTAT there
  would save a few %.
- `aot_locals.txt` was chosen at 0.98; regenerating with other profiles may want a new list
  (unknown heads are direct, which was within ~1 % of the best per region).

## 13. Pass 5 (2026-11-24): cycle-level anomalies, FFT_RPT, underflow, hardening flags

### What changed

| Item | Model | Where |
|---|---|---|
| 15000005 | loop register loads lost on a same-cycle DMA access to their block (section 7 row 4) | `a5_fail` in ureg_load; `sharc_dma_read32` / `_write32` / `_mark` (sharc_iop.c moves its DMA words through them; FIR / IIR mark each buffer's ends once per channel, their words move at one cycle) |
| 15000023 | three-column DM accesses of the first slot of a taken VISA JUMP / CALL (Md, Ic) (DB) fail (row 13) | `a23_arm` (x_t9 / exec, filtered by `SharcDec.pxm` and IMDW), `a23_prepare` (`acc_scan`: the access decoder with the bus), `a23_kill` in the move paths |
| 15000024 | two-deep write FIFO per block, stale VISA fetches, lazy / full tracking (row 14) | `a24_*`, `CM_VISA`, `sharc_fetch`, `dec_fill`, `sharc_core_step` (a24_drain / a24_pre / a24_post), the run loop (H_decode, IDLE) |
| 15000010 | Ia = BITREV(Ib, data32) latches as type 7 (row 5) | `x_t19e`, exec type 19, generator (`rc_reads_i`, template as x_t19) |
| FFT_RPT | repeat frames at the HWR 7-20 frame time from frame 1's data / output TCBs (2.2 FFT row) | `fft_run`, `fft_event`, SH_EV_FFT |
| Underflow | Fx * Fy rounded to zero from non-zero inputs: MU / MUS; SCALB below the denormal range: AUS (2.1) | mul_op_i slow path, mul_op_v (register-cached) fast-path test, alu SCALB |
| Hardening | every function of sharc_core.c / sharc_iop.c and the aot_f_ / aot_r_ / aot_g_ functions skip QEMU's `-fzero-call-used-regs=used-gpr` (`SH_FAST`, sharc_core.h; the generator emits it, the shipped sharc_aot.inc got exactly that prefix, no other change) | |
| Tools | `sasm.py .visa ADDR` (VISA code in the 48-bit forms); `sharc_run` prints `HOST anom` (how often each anomaly acted); debugger (`sharc.c` wmem), loader (`sharc_run --prog`) and `sharc_boot_blocks` writes are not core / DMA writes for 15000024 (`ext_write`) | |

Not done: 15000012 (section 7: needs a decision on the value the next instruction sees), the
first-fetch case of 15000024 (row 14), FFT COEFFSEL / PCI / frame-1 timing.

### Tests (sharcbm)

- `t_anom2` (20 checks): 15000005 (a 1-instruction `CURLCNTR = DM(I0, M0)` loop over a block-2
  array ends at the first conflict with a UART DMA in block 2; block 3, the data-register
  workaround and no DMA run all K + 1 loads), 15000023 (scenario 2 load and store, scenario 1
  40-bit load with IMDW2, scenario 3 RFRAME; second slot, PM bus, PC-relative and ISA forms
  unaffected), 15000024 (the list's example: the old `R1 = 0xABCDEF12` runs; workaround 1 with two
  writes, one write not enough, workaround 2 with a call into block-1 code, a loop running the
  patched instruction twice still sees the old word, ISA code unaffected).
- `t_fft_rpt` (17, generated by `fft_ref.py --rpt`): frame 2 320 CCLK after frame 1 (N = 16),
  DFT of the buffer the core rewrote meanwhile (data TCB re-read, twiddles kept), CPIFFT while
  repeating / after FFT_EN cleared, no frame after the stop.
- `t_fpx` +5 (MU / MUS from a product rounded to zero, none with a zero input, SCALB AUS),
  `t_anom` check 4 now expects the old Ia after the enhanced BITREV.
- Translated blocks against the interpreter on these programs (blocks generated from each
  program's own profile, as rc_fuzz does): t_anom, t_anom2 (99 % of the instructions in blocks,
  all three anomalies acting: `HOST anom 15000005 1, 15000023 4, 15000024 stale 3 arms 3`),
  t_fpx, t_fft_rpt: identical.

### Exactness (Icom's program)

- Standalone busy CPU-link replay (1.2 G cycles, tone + scope) and boot (200 M cycles), blocks and
  `SHARC_AOT_OFF=1`, every build of this pass: identical to the base (local main 270452a) in
  every non-HOST line. Counters: 15000005 0, 15000023 0 (its returns have RFRAME in the slot with
  IMDW clear), 15000024 one arm at boot (48-bit write to 0x1315D8, cycle 7.18 M, lazy until an
  IDLE 1.55 M cycles later, no stale fetch). So none of the modelled anomalies changes Icom's
  program in these runs.
- rc_fuzz.sh seeds 1-1000 (regions): all ok, every seed ran blocks (on the first commit of the
  pass and again on the final source).
- `run_remote.sh --suite quick,sharc,sharcbm,c55 -j 3` on the QEMU build of the final source:
  **46 / 46 PASS** (determinism :sharc / :thread / :dvaot / :c55 / :c55thread / :c55cross,
  sharc_bm 344 checks, c55_periph 79 / 79, c55_bm 10 / 10, the sharc and c55 functional tests);
  the same 46 / 46 on the build before the accelerator-mark change.

### Speed (standalone busy replay, QEMU's compile flags, `perf stat` in a container)

Built like QEMU builds the files (`-O2 -fwrapv -fno-strict-aliasing -ftrivial-auto-var-init=zero
-fzero-call-used-regs=used-gpr -fstack-protector-strong`), the 1.2 G-cycle replay, interleaved
runs, image q705shc-perf:1 (rza1h-dev + linux-tools, `--cap-add PERFMON --cap-add SYS_ADMIN`):

| Comparison | host instructions | cycles (mean of the rounds) |
|---|---|---|
| this pass's source with `SH_FAST` against the same with `-DSH_FAST=` (3 rounds) | 46.04 G -> 43.65 G (-5.2 %) | 15.11 G -> 14.66 G (-3.0 %) |
| the whole files with `-fzero-call-used-regs=skip`, for reference (5 rounds, earlier source) | -5.1 % | -2.2 ... -3.0 % |
| final against the base 270452a (5 rounds) | 45.22 G -> 43.65 G (-3.5 %) | 14.83 G -> 14.70 G (-0.9 %) |

So the anomaly models cost ~1.8 % host instructions on Icom's replay (the per-instruction parts:
the 15000023 test on every taken VISA indirect DB jump, the register-cached multiply's zero test,
the DMA marks on the per-word DMA paths, the translated-block entry flag), which the hardening
opt-out more than pays back. A first version marked every accelerator word (FIR / IIR) and cost
+5.5 % instructions; the accelerators now mark each buffer once per channel.

## 14. Speed under host load (2026-11-24/25)

Goal: the three busy threads (TCG, `sharc-ifdsp`, `c55-dvdsp`) at or above real time under
moderate host load (the live host often has load 7-10). Branch `worktree-agent-aa5e82a8d3d927956`
(commits 45a2e76, d3aa159, merge of main 960ece0, then the tie-break / fallback commit). Only
`sharc.c`, `sharc.h`, `c55x.c` (where and how the threads wait and run) and `rt_speed.sh`
changed: nothing any core computes.

### Measuring

- Synthetic load: `ld/bench.sh TAG N ROUNDS SCEN "BINS"` in the compute tree starts N busy
  threads (`alpine:3`, `sh` loops, unpinned, `--network none`) in their own container for the
  runs, then `rt_speed.sh` interleaves the binaries (30 virtual s). `rt_speed.sh` gained
  `RT_CPUSET` (docker `--cpuset-cpus`) and `RT_ICOUNT` (`-icount` options; default unpaced).
- Who waits: the SHARC report lines, `perf record -e cycles:u` of the running QEMU from a
  `--pid=host` container (image `q705ld-perf:1` = rza1h-dev + linux-tools), per-thread context
  switches and last CPU from `/proc/PID/task/*/{status,stat}` (`ld/csw.sh`, `ld/where.sh`).
- Host: Ryzen 9 9950X, 16 cores / 32 logical CPUs, two L3 domains (CPUs 0-7 + 16-23, 8-15 +
  24-31), `PAUSE` = 12 ns (a spin of 20000 loops = 240 us).

### What the profile showed

1. **The load mostly costs clock speed.** Active cores at 8 busy threads: ~4.8 GHz, at 16:
   ~4.6 GHz, against 5.5-5.7 GHz for a few busy cores. The SHARC thread's CPU per virtual second
   ("run cpu") rose from 69 % (no load) to 77-80 % (8 threads) and 120-126 % (16 threads, every
   core with a busy SMT sibling). With 8 busy threads that alone takes 1.11x down to ~0.96x.
2. **Placement.** All three threads are always running or spinning, so the scheduler treats
   them like any busy thread: sampled once per second with 8 busy threads, each was on another
   CPU each second, across both L3 domains, usually next to a busy SMT sibling. With the whole
   container pinned (load 6-7 from other users): to the idle L3 domain 1.060 / 1.068x against
   0.991 / 0.973x unpinned (interleaved), to the busy one 0.937 / 0.845x; 4 logical CPUs on 2
   cores (`8,9,24,25`) 0.659x, run cpu 110 %.
3. **Spinning is right while each thread has a CPU.** Split of the TCG thread (perf, dv, no
   extra load): ~79 % guest code and devices, ~16 % spinning on the DSPs, ~5-8 % QEMU's own
   mutexes (BQL for MMIO, timer lists); the DSP threads spin 20-25 %. Short spins everywhere
   (1000 loops, then sleep) with 8 busy threads: 0.885x against 0.994x (wake-up latency).
   **But when the threads share CPUs**, a spinning thread holds the CPU the other needs: all
   three on 2 logical CPUs (`8,24`) 0.248x; short spins there 0.389x. Involuntary context
   switches: 20-35 / s per thread unpinned at load 5-7, 300-600 / s on 2 CPUs.
4. **Coupling (unchanged, for the record).** The CPU's waits in dv are ~0.19 s per virtual s:
   SHARC pin reads ~1900 / s at ~42 us behind (0.055 s; the CPU's time jumps at idle warps, the
   DSP then computes the interval while the CPU waits), the SPI link ~12 200 rendezvous / s at
   8 us behind (0.075 s: the 8 us of a byte at the link clock), the C5517 ~0.04 s. The SHARC
   publish timer (section 11) does not change the pin reads, so these waits are DSP compute,
   not visibility; with W fixed they shrink only with faster DSP code.

### What changed

- **Adaptive spin** (`rza1h_spin_budget`, `rza1h_spin_check`, sharc.c / sharc.h; used by all six
  wait loops in sharc.c and c55x.c): each waiting thread counts its involuntary context switches
  per 10 ms window (`getrusage(RUSAGE_THREAD)`); at >= 200 / s, or when a 64-loop check interval
  inside a spin took > 30 us (preempted in the spin), its spins are cut to 256 loops before it
  sleeps. Knobs: `RZA1H_SPIN_WINDOW_NS`, `RZA1H_SPIN_IVCSW` (0 = off), `RZA1H_SPIN_SHORT`; the
  spin counts themselves: `RZA1H_SHARC_WSPIN` / `_RVSPIN`, `RZA1H_C55_SPIN` / `_WSPIN` /
  `_RVSPIN` / `_CLKSPIN` (defaults as before). The report's spin line counts the contended
  windows (1-4 % of them unpinned at load 5-7).
- **Placement** (`rza1h_lockstep_place`, every second of wall time from the SHARC board tick):
  per-CPU busy time from `/proc/stat` and each registered thread's CPU time and last CPU from
  `/proc/self/task/TID/stat`, our own share taken out; the threads go to the L3 domain with the
  most free logical CPUs (another one only with 2 more free; every allowed CPU again when no
  domain has 4 free), each on one core of it (both SMT siblings; it moves only when others load
  its core by >= 0.5 CPU and the best free core has 0.5 less; among cores within 0.3 of the best
  the process id picks, so that several QEMUs do not chase the same core; a core with >= 0.7
  CPU of other load is not taken: the thread gets the domain). Allowed CPUs = the process
  affinity at the first call (a container's cpuset). `RZA1H_LOCKSTEP_L3=0` off, `=domain`
  domain only. The report's spin line shows the domain and the core moves (7-10 over a run).

### Speed (`rt_speed.sh`, 30 virtual s, interleaved; base = main 960ece0, new = merged branch)

| busy threads | dv base | dv new | rx base | rx new | load (1 min) |
|---|---|---|---|---|---|
| 0 | 1.105x | 1.121x | 1.322x | 1.351x | 5-12 (decaying from the runs before) |
| 4 | 1.026x | 1.043x | 1.234x | 1.234x | 8-10 |
| 8 | 0.957x / 0.978x / 0.954x | 0.988x / 0.996x / 0.984x | 1.138x | 1.200x | 8-12 |
| 16 | 0.609x | 0.572x | 0.609x | 0.760x | 17-20 |
| 3 threads on 2 CPUs (`8,24`, base 6a9d54b) | 0.248x | 0.348x (spin only) | | | 6-7 |

Earlier steps at 8 busy threads (same series, base 6a9d54b): base 0.956 / 0.956x, spin only
0.974x, domain only 0.988 / 0.996x, cores 1.013 / 1.008x. At 16 busy threads every core has a
busy sibling and the runs scatter by ±10 % with where the busy threads happen to sit (run cpu
80-126 %); see the confirmation runs below.

Confirmation on the final build (with the tie-break and the >= 0.7 rule), interleaved against
main 960ece0: 8 busy threads dv 0.927x -> 0.989x (load 13); 16 busy threads dv 0.586 / 0.595x
-> 0.592 / 0.619x.

### Tried and not kept

| Idea | Result |
|---|---|
| Short spins always (all six loops 1000, then sleep) | 8 busy threads: 0.885x against 0.994x (wake-up latency; spins are right while each thread has a CPU) |
| All spins 300 (oversubscribed only) | 2 CPUs: 0.389x against 0.248x; an always-on version of what the adaptive spin does there |
| Preemption seen only inside spins (first version) | ~25 detections / s on 2 CPUs, 0.265x: the thread is mostly preempted while working, so the window count of involuntary switches is the signal |
| `RZA1H_SPIN_IVCSW=50` | 2 CPUs 0.368x against 0.348x at 200; kept 200 (1-4 % false contended windows unpinned at 200) |
| L3 domain only, no cores | 8 busy threads 0.988 / 0.996x against cores 1.013 / 1.008x |

### Open

- **Clock speed is the load penalty that remains** (~13 % at 8 busy threads, more at 16): only
  less work per virtual second helps there. On the critical path that is the TCG thread (~79 %
  of its time is guest code and devices: JIT code ~17 %, `helper_lookup_tb_ptr` ~15 %, QEMU's
  mutexes 5-8 %, the sub CPU's GPIO `af_level` ~2 %) and the waits on the DSPs (~16 %, DSP
  compute after the CPU's idle warps and per SPI byte; they shrink with faster DSP code, ~1 % of
  dv per 10 % of SHARC work).
- 16 busy threads (every core with a busy sibling): ~0.6x; the SHARC thread's work per virtual
  second rises to 120-126 %. Neither waiting nor placement can fix that.
- The paced live mode (`-icount shift=3,align=on`) was not measured under load: there the CPU's
  idle time is wall time in which the DSPs catch up, so the coupling waits above should matter
  less than in the unpaced `rt_speed` runs; `RT_ICOUNT=shift=3,align=on` measures it (ratio
  capped at ~1.0x, a shortfall is lateness).
- A run pinned to CPUs `0,1,8,9` with the base binary stalled at boot (virtual 0.71 s for 13
  min: the C5517 thread spinning at its limit, the main and TCG threads on CPU 0 in a futex
  ping-pong in `main_loop_wait` / `rr_wait_io_event`); not reproduced, not investigated further.
- Deterministic run-ahead beyond W (e.g. to the end of an SPI byte the CPU has started) would
  need a proof that no other CPU action can reach the DSP before it (PSVS, reset, FPGA writes
  that change the rendered IF streams); not attempted.

### Exactness and tests (final build c704536 = merged main 960ece0 + this work)

- `run_remote.sh --suite quick,sharc,sharcbm,c55 -j 3 --retries 1` (local, prefix q705ld):
  **46 / 46 PASS** (1214 s), no retries; determinism :sharc / :thread / :dvaot / :c55 /
  :c55thread / :c55cross 4 / 4 each, sharc_bm, c55_periph 151 / 151, c55_bm 15 / 15.
- SHARC standalone (`shc/ref.sh`: busy CPU-link replay 1.2 G cycles with tone + scope, boot
  200 M cycles): blocks identical to `SHARC_AOT_OFF=1` in every non-HOST line (sharc_core.c /
  sharc_iop.c are unchanged by this work).
- `rc_fuzz.sh 1 1000 4`: 1000 / 1000 ok, every seed ran blocks.
- C5517: RX `stop: pc=015f1a insns=829212596`, DVO dfdaf987c8cf; TX DVO 70d8fc960cc3
  (`ld/c55bench.sh`, command lines in c55x_status.md); checker `--app --n 40` 6556 / 0,
  `--pairs` 5224 / 0.
