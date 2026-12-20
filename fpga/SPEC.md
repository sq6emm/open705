# IC521 (Cyclone 10 LP 10CL025ZU256I8G): hardware interface and design spec for an open FPGA design

Date 2026-11-22. Scope: everything our own FPGA design for IC521 must connect to, taken from the
IC-705 Service Manual (SM) schematics and the firmware/emulator research, plus the choices made
where the SM is silent. The RTL is in `fpga/` (`fpga/README.md`); this file is its interface
contract.

Tags: **[C]** confirmed from the SM image, a datasheet, the firmware or a live emulator run;
**[G]** guessed or chosen by us. Nothing here has been, or may be, written to a real radio.

Tags since the schematic audit of 2026-12-07 (`SCHEMATIC_AUDIT.md`; corrections marked "2026-12-07"
below): **[C]** on a board fact = seen on a crop of the SM, cited as `pNN x y w h` (PDF page, region
in points, for `tools/smview.sh crop`); **[L]** = read from the board-layout artwork (SM p.61), lower
confidence than the schematic; **[R]** = a data-sheet fact recalled from memory, not checked against
the document; **[G]** = guess. Rows not marked 2026-12-07 keep their 2026-11-22 tags; the audit
compared every ball row of section 1 with p.83 and found the ball / net / bank right in all of them.

Tags since the data-sheet check of 2026-12-07 (`DATASHEET_CHECK.md`, which holds the quotations):
**[D]** = read in a manufacturer's document saved in `docs/datasheets/` (HB = Cyclone 10 LP
handbook 683777, DS = Cyclone 10 LP device data sheet 683251, PCG = pin connection guidelines;
AD9266 Rev. B, AD9704/05/06/07 Rev. F and ADP2370 Rev. E are archived copies of the Analog
Devices files). The AD9266 / AD9706 rows of sections 2 and 3 tagged "C (datasheet)" were written
from memory on 2026-11-22; the rows on pin numbers, interleaving, timing, data format, DCO delay
register, over-range default and the DAC latch were compared with those two documents on
2026-12-07 (DATASHEET_CHECK 8) and are right except where a row says otherwise; the SPI protocol
rows (word format, maximum SCLK) were not re-read. Still **[R]** in this file: nothing about the FPGA,
the converters or the regulators; only the AK4951 statement in section 4 (AKM data sheet missing).

Sources: SM p.77 (block diagram), p.81 (MAIN 2/8, IF-DSP), p.82 (MAIN 3/8, ADC/DAC), p.83
(MAIN 4/8, FPGA), p.85 (main CPU), p.86 (MAIN 7/8, sub CPU / ALC), rendered at 300 dpi and read
from the images; AD9266 datasheet Rev. B (Analog Devices, D08678-0-3/16(B)); the sub-CPU
firmware (`aux2.application.bin`, E 1.40) for the FP link; `dsp.image.bin` (E 1.40) for the flash
layout; `docs/research/fpga_scope.md`, `dsp_mock.md`, `pin_map.md`, `adjust_mode.md`,
`re/notes/DSP705_RE.md`.

## 0. Summary of what the SM shows and hides

- **The RX ADC block and the TX DAC block on p.82 are empty dashed boxes** (shield cans MP371 /
  MP401). Their parts, nets and the FPGA balls that reach them are **not drawn**: on p.83 those
  **27** balls end in short stubs with no net name and no cross (2026-12-07: N1 in bank 2 is the
  27th, `p83 590 195 80 70`) [C]. The board views (pp.8-10) only say "under the shield case", but
  the **board layout drawings p.61 / 63 / 65** (MAIN UNIT, bottom view) show the copper around the
  FPGA with reference designators: two 32-pin QFN parts **IC401** (12 lines from banks 4 / 5 through
  the resistor arrays R491..R493) and **IC471** (8 lines from bank 3 through R478 / R479), and
  R521..R525 at the five bank-2 balls (`p61 640 440 150 150 700`) [L]. None of these designators is
  on a schematic sheet. The converter part numbers are **not in the SM** [C: no such text on any
  page, audit].
- RX ADC = **Analog Devices AD9266** (16-bit, 1.8 V, 32-LFCSP), identified earlier from board
  photos (`re/notes/DSP705_RE.md`) [from photos, not from the SM; not checkable on a crop]. Its
  datasheet pinout (8 interleaved output pins + DCO + MODE/OR + 3-wire SPI = 13 lines) was said
  to match the stub count of the 1.8 V banks exactly; with N1 there are **14** stubs on banks 2 / 3
  (5 + 9), so one bank-2 ball is unexplained and the count argument no longer closes
  (2026-12-07) [G for every ball's function].
- TX DAC = **Analog Devices AD9706BCP** (TxDAC, 12-bit, 175 MSPS, 32-LFCSP), read from the board
  by the user, next to the AD9266 [C: board marking, user]. 2026-12-08 the owner gave the marking
  verbatim as **"TxDAC 97068"**, and confirmed the ADC as AD9266 from a photo [O]. Reading "97068" as
  AD9706 + a further character is our interpretation, consistent with ICOM's DAC words (dsp/CONVERTERS.md
  section 8). Its 12 parallel CMOS inputs match the
  12 stubs of the 3.3 V banks 4/5 exactly (section 3) [C count, G order].
- Clock: **X411 = 64.512 MHz TCXO** (Icom part CR-1089, VCONT from `REFV`). The frequency is
  printed on the p.77 block diagram only; p.82 prints the part number CR-1089 [C per the audit,
  `p82 240 420 280 100`; not re-cropped here]. 64.512 MHz = 1344 x 48 kHz.

## 1. Every ball of IC521 that is used

Bank voltages from the p.83 supply rails [C]: **bank 1 3.3 V, bank 2 1.8 V, bank 3 1.8 V,
bank 4 3.3 V, bank 5 3.3 V, bank 6 3.3 V, bank 7 3.3 V, bank 8 3.3 V**. VCCINT = FPGA1R0V from
IC502 TPS62300 (the "Z" device is the 1.0 V core option), VCCA = FPGA2R5V from IC503 TLV70025,
VCCIO 1.8 V from IC501 TPS62300 (1R8V). IO standard: 3.3-V LVCMOS on the 3.3 V banks
(3.3-V LVTTL for the configuration pins), 1.8 V LVCMOS on banks 2/3 [G for the exact
standard; the voltage is C].

"Dir" is seen from the FPGA. "22R" = a 22 ohm series resistor next to the FPGA. It does **not**
reliably mark the driver end (2026-12-07): FRM, BCLK and MCLK have 22 ohm at every end (FPGA R536 /
R544 / R537, IC202 R244 / R246, codecs R258..R260, IC602 R672 / R673, CPU R735 / R703), and DSPCK /
DSPCS / DSPR and PSVS have it at the CPU only. The direction of a net is what the off-sheet port
arrows show (`p83 960 150 200 160`, `p81 920 665 200 90`, `p83 960 470 200 100`) [C].

### Bank 1 (3.3 V): DSP data links, configuration, JTAG

| Ball | Pin function | Net | Dir | Connects to | Tag |
|---|---|---|---|---|---|
| C2 | DIFFIO_L3p | DFR_WFM (R533 22R) | out | IC202 DAI_P06 (ball M11) | C |
| D1 | DIFFIO_L4n | DFR_RXIF (R534 22R) | out | IC202 DAI_P01 (N6) | C |
| G2 | DIFFIO_L6p | DFR_SCIF (R535 22R) | out | IC202 DAI_P07 (M8) | C |
| G1 | DIFFIO_L6n | DFX_TXIF | in | IC202 DAI_P03 | C (DAI pin from the p.81 label position) |
| H2 | DATA0 | RBT_DI | in (config) | CPU P4_3, R584 100k pull-up, ball A11; IC553 SO (pin 2) **inferred**: pins 1 and 2 of IC553 are drawn as unnamed stubs (`p83 780 630 180 125`) | C net / G flash pin (2026-12-07) |
| H1 | DCLK | RBT_CK | in (config) | IC553 SCK (pin 6), CPU P4_0 (RSPI4 RSPCK) | C |
| F4 | nSTATUS | RBT_ST (R581 10k pull-up) | od | CPU P2_3 | C |
| H5 | nCONFIG | RBT_CFG (R582 100k pull-down) | in | CPU P2_2 | C |
| J3 | nCE | GND | in | | C |
| H4 / H3 / J5 / J4 | TDI / TCK / TMS / TDO | FPTDI / FPTCK / FPTMS / FPTDO | | IC551/IC552 74LVC2G17 buffers (R551..R553 22R), R554 1k TCK pull-down. No JTAG connector, pad or check point is drawn on any sheet (audit 4.2): where the buffer inputs end is not known | C buffers / G pads (2026-12-07) |
| C1, D2, E2, E1, F3, **B1** | DATA1/ASDO, FLASH_nCE, DIFFCLK_0p/n, VREFB1N0, IO | not connected (crossed) | | | C `p83 735 150 230 135` (2026-12-07: the crossed IO ball is B1; F1 is a ground ball) |

### Bank 2 (1.8 V): ADC control

| Ball | Pin function | Net | Dir | Connects to | Tag |
|---|---|---|---|---|---|
| J2, J1, **N1**, P2, P1 | DIFFIO_L7p/n, **L13n**, L15p/n | hidden (stubs) | | unknown (RX ADC block is a guess) | C `p83 590 195 80 70`: five stubs, no name, no cross (N2 above N1 is crossed); [L] each is routed through a resistor R521..R525 (`p61 640 440 150 150 700`) |
| — our assignment | | J2 = ADC_SCLK, J1 = ADC_SDIO, P2 = ADC_CSB, P1 = ADC_OR; **N1 = not assigned** | **none driven since 2026-12-08** (inputs / tri-state) | AD9266 pins 5, 6, 4, 23 | **G, and contradicted for J2 / J1**: [M] J2 / J1 / P2 high, P1 / N1 low with no FPGA pull (M2_DISCOVERY 11.3a), while SCLK / SDIO have 30k pull-downs in the AD9266 |

Other bank-2 balls (K2, K1, L2, L1, N2, M2, M1, L3, K5, L4, R1) are crossed [C, same crop / audit 1.2].

Reason for the guess: the AD9266 at 1.8 V needs 8 data + DCO (bank 3) and CSB/SCLK/SDIO/OR
(4 more balls). **That makes 13; the drawing has 14 stubs on banks 2 / 3** (2026-12-07), so the
"exact count" no longer supports the assignment and N1's function is open (a fifth ADC line, e.g.
a second mode pin, or something else). The discovery run observes it on channel 60. The IF-DSP owns the ADC's SPI chip select `SCS_ADC` (p.81),
which also enters the FPGA (C14): the FPGA level-shifts the DSP's 3.3 V SPI to the 1.8 V ADC.

### Bank 3 (1.8 V): ADC data

| Ball | Pin function | Net | Dir | Our assignment | Tag |
|---|---|---|---|---|---|
| R3, T3, R5, T5, R6, T6, R7, T7 | DIFFIO_B2p/n, B6p/n, B7p/n, B8p/n | hidden | in | AD9266 **D15_D14 .. D1_D0 in this order** (R3 = MSB pair; reversed 2026-12-08, the .qsf follows) | C used / **M** order (M3 run: R3 and R6 toggle at exactly fs, T3 / R5 / T5 static, T6 / R7 / T7 noise: only the reversed order fits; M2_DISCOVERY 11.2) |
| T8 | DIFFCLK_6n (dedicated clock input; **no weak pull-up exists on this ball**, not even during configuration [D: HB 5.6.3]) | hidden | in | AD9266 DCO (pin 22) | C used / **M** a 64.5 MHz clock, same count as T9 ±1 (M2_DISCOVERY 11.1); DCO role [L] (via -> R477 at IC471) |
| others (N3, P3, N5, N6, M7, L8, M8, N8, P8, R8, R4, T4, P6, T2, M6, L7) | | NC | | | C |

### Bank 4 (3.3 V): TX DAC data and the FPGA's TCXO clock

| Ball | Pin function | Net | Dir | Our assignment | Tag |
|---|---|---|---|---|---|
| R11, T11, R12, T12, R13, T13, T14, T15 | DIFFIO_B17p/n, B18p/n, B20p/n, B23p/n | hidden | out (**tri-stated in the synthesised design since 2026-12-08**: transmit banned; [M] all 12 DAC balls read high with no pull, something may hold them) | DAC D0..D7 (both hypotheses of section 3 agree here) | C used / **G** order, [L] supports it |
| T9 | DIFFCLK_7n (dedicated clock input; no weak pull-up exists on this ball [D: HB 5.6.3]) | hidden | in | **clk_sys, 64.512 MHz** from IC412 (**[M] 2026-12-08: a clock on T9, 64.466 .. 64.531 MHz within the probe's gate resolution**, M2_DISCOVERY 11.4) (SN74LVC1G04 "AMP" fed by the TCXO). p.77 draws one line into the FPGA block (`p77 330 150 240 260`; that its source is IC412 is the audit's reading of the part of the diagram left of that crop); on p.82 R420 only enters the TX DAC box | C (p.77 only) that a clock copy feeds the FPGA / **G** ball; [L] T9 has the widest trace and no resistor array (audit 2.3) |
| N9, R10, T10, N12, R9, P14, R14, P11, M10, N11, P9 | | NC | | | C |

### Bank 5 (3.3 V): FP link and the rest of the DAC

| Ball | Pin function | Net | Dir | Connects to | Tag |
|---|---|---|---|---|---|
| K15 | DIFFIO_R10p | FP_STB | in | sub CPU IC901 PA10 (R905) | C |
| K16 | DIFFIO_R10n | FP_CLK | in | PA8 USART1_CK (R907) | C |
| L16 | DIFFIO_R11n | FP_TXD | in | PA9 USART1_TX (R906) | C |
| N15, N16, R16, P16 | DIFFIO_R13p/n, R15p/n | hidden | out | DAC D8..D11: **order disputed**, two hypotheses in section 3 | C used / **G** order |
| J13, J14, J15, J16, L15, L13, M15, M16, L14, N14, P15 | | NC | | | C |

### Bank 6 (3.3 V): misc outputs, CONF_DONE, MSEL

| Ball | Pin function | Net | Dir | Connects to | Tag |
|---|---|---|---|---|---|
| C15 | DIFFIO_R1p | AMS | out | p.86: **emitter of Q1056** LDTA114EE (PNP with built-in 10k + 10k [D]; its base lead is on ground, its collector goes through R1068 2.7k to the base of Q1055) **and the gate of Q1054 RUM002N02** (switches R1058 1.8k to ground at IC1051) (`p86 860 290 300 320`, symbol enlarged on `p86 890 530 150 90 1200`; corrected 2026-12-07: the earlier "input of Q1056" was the wrong way round); no discrete pull resistor drawn, but Q1056 puts 20k (14 .. 26k) from AMS to ground; AMS high sources about 1.2 mA | C net, D resistors / G meaning ("AM switch": changes the APC loop in AM) |
| C16 | DIFFIO_R1n | HF_FILS | out | "To MAIN UNIT 3/8 (ADC/DAC)": into the RX ADC block | C net / G meaning (HF anti-alias filter select) |
| G16 | DIFFIO_R5n/INIT_DONE | NASBS | out | p.86: gate of Q1051 RUM002N02, **R1086 100k to ground** (`p86 900 300 230 300`) | C net / G meaning |
| H14 | CONF_DONE | RBT_BT (R587 10k, R545 100k) | od | CPU P2_7; Q521 RZM002P02 drives DS521 (LED, R532 270R) | C |
| H13, H12, G12 | MSEL0, MSEL1, MSEL2 | GND, GND, 1R8V | | **MSEL[2:0] = 100** = passive serial, fast POR (3 .. 9 ms), configuration voltage 3.3 / 3.0 / 2.5 V. MSEL2 is on the **1R8V rail, not on VCCA** as the handbook asks ("hardwire the MSEL pins to VCCA or GND"); the MSEL inputs are powered from VCCINT and have 9 k to ground, so 1.8 V is a valid high once IC501 is up | C wiring (`p83 540 590 220 180`); D meaning (HB Table 44 for packages without MSEL[3], HB 6.3.1, Table 45, PCG) |
| F15 (CLKUSR), F16 (nCEO), G15 (CRC_ERROR), E15, E16 (DIFFCLK_2p/n), F14 (VREFB6N0), F13, B16, D16, D15 | | NC (crossed): **10 balls** | | | C `p83 515 640 220 125` (2026-12-07: 10, not 11) |

### Bank 7 (3.3 V): DSP boot, ADC SPI select, handshake

| Ball | Pin function | Net | Dir | Connects to | Tag |
|---|---|---|---|---|---|
| D9 | DIFFIO_T15p | RBT_DO_IF (R526 22R) | out (bidir) | IC202 DPI_P01 (SPI MOSI) | C net, G DPI pin |
| C9 | DIFFIO_T15n | RBT_DI_IF (R527 22R) | out? | IC202 K1 DPI_P02 (R236 22R) | C net and DPI pin (`p81 230 620 300 170`). **Direction not settled**: the p.83 port arrow points out of the FPGA sheet (`p83 960 150 200 160`), the p.81 port arrow points out of the DSP sheet (`p81 920 665 200 90`) (2026-12-07) |
| B10 | DIFFIO_T16p | RBT_CS (R528 22R) | bidir | CPU P4_1 (R586 100k pull-up); IC553 CE# (pin 1) **inferred** (unnamed stub, `p83 780 630 180 125`) | C net / G flash pin (2026-12-07) |
| A10 | DIFFIO_T16n | RBT_CK (R529 22R) | bidir | IC553 SCK, CPU P4_0, FPGA DCLK (R585 100k) | C |
| B11 | DIFFIO_T20p | RBT_DO (R530 22R) | bidir | IC553 SI (pin 5), CPU P4_2 (R583 100k) | C |
| A11 | DIFFIO_T20n | RBT_DI | in | CPU P4_3, FPGA DATA0 (R584 100k); IC553 SO inferred (as H2) | C net / G flash pin |
| B12 | DIFFIO_T21p | RBT_CS_DV | in | IC602 DV-DSP (arrow into p.83) | C |
| A12 | DIFFIO_T21n | RBT_CK_DV | in | IC602 | C |
| B13 | DIFFIO_T22p | RBT_DO_DV | in | IC602 | C |
| A13 | DIFFIO_T22n | RBT_DI_DV (R531 22R) | out, **driven only in route 3 since 2026-12-08** (C5517 P6 = SPI_RX in its boot but muxed with UHPI_HD[0], an I/O [D tms320c5517.pdf]) | IC602 P6 (R622 10R); **R657 100k to 3R3V** (`p84 800 570 230 110`, rail `p84 780 300 140 290`) | C |
| D14 | DIFFIO_T24p | HSK0 | in | IC202 HSK0 / CPU P7_6 | C |
| C14 | DIFFIO_T24n | SCS_ADC | in | IC202 SPI chip select for the ADC (p.81) | C net, G meaning |

### Bank 8 (3.3 V): serial clocks, CPU command-bus taps, DC-DC sync

| Ball | Pin function | Net | Dir | Connects to | Tag |
|---|---|---|---|---|---|
| A3 | DIFFIO_T2p | FRM (R536 22R) | out | six pins on five parts, each behind 22R: IC202 N14 DAI_P14 (R244, `p81 500 400 200 45`), codecs IC251 / IC301 pin 13 LRCK (R258 / R308, `p81 590 250 180 60`), IC602 M11 FSX + L12 FSR tied together (R672, `p84 420 130 300 190`), CPU C21 P2_9 (R735, `p85 480 205 160 170`). No pull resistor drawn. The FPGA is the source by the port arrows of all four sheets | C (2026-12-07) |
| A2 | DIFFIO_T2n | MCLK (R537 22R) | out | IC202 CLKIN (F1) and codec MCLK, IC602 | C |
| B3 | IO | BCLK (R544 22R) | out | IC202 DAI_P04, IC602, CPU P2_8 (SSISCK0) | C |
| B4 | DIFFIO_T3p | RBT_CK_IF (R538 22R) | bidir | IC202 DPI_P03 (SPICLK) | C net, G DPI pin |
| B7 | **DIFFIO_T9p/DATA4** | RBT_CS_IF (R541 22R) | bidir | IC202 K2 DPI_P04 (SPIDS) | C `p83 735 465 230 150` (2026-12-07: B7 is printed DIFFIO_T9p/DATA4; DIFFIO_T7n is A6), `p81 230 620 300 170` |
| A4 | DIFFIO_T3n | DSPCS | in | CPU AA7 **P3_1** (R705 22R) -> IC202 L4 DPI_P06; R239 100k to 3R3V | C `p85 480 205 160 170`, `p81 230 620 300 170` (2026-12-07: P3_1, not P3_0) |
| B5 | DIFFIO_T5p | DSPR | in | CPU Y7 P3_2 (R706 22R) -> IC202 L3 DPI_P08 | C same crops |
| A5 | DIFFIO_T5n/DATA7 | DSPCK | in | CPU AB6 P3_0 (R704 22R) -> IC202 K3 DPI_P05 | C same crops |
| A7 | DIFFIO_T9n | PSVS | in | CPU P7_3 (power save) | C |
| B6 / A6 | DIFFIO_T7p / T7n | DCCLK1_P / DCCLK1_N (R539/R540) | out | p.80: **DCCLK1_P** -> R5 0R -> pin 4 SYNC of **IC2 and IC3** (both ADP2370ACPZ), **R7 100k to ground**; **DCCLK1_N** -> R1 0R -> pin 5 SYNC of **IC1** TPS62110RSAR, **R2 100k to ground** | C `p80 50 140 330 150`, `p80 50 250 330 250`, re-read `p80 40 130 350 380 300` (2026-12-07) / D sync ranges: IC1 0.8 .. 1.4 MHz, IC2 / IC3 0.8 .. 1.6 MHz (FSEL high) / G what Icom sends. Ours: section 4.1 |
| F8 / E8 | DIFFIO_T10p / T10n/DATA2 (F8 is DIFFIO_T10p/DATA3) | DCCLK2_P / DCCLK2_N (R542/R543) | out | **DCCLK2_P** -> pin 8 MODE/SYNC of **IC41** TPS62300DRC (p.80, **R45 100k to ground**) and of **IC201** TPS62300DRC (1R2V for the IF-DSP, p.81, **R203 100k to ground**); **DCCLK2_N** stays on p.83: pin 8 MODE/SYNC of **IC501** (1R8V, **R504 100k to ground**) and **IC502** (FPGA1R0V, **R507 100k to ground**) | C `p80 780 150 330 130`, `p81 50 110 400 110`, `p83 60 100 320 130`, `p83 100 460 300 210` (2026-12-07: destinations corrected) / D sync range of all four: 2.65 .. 3.35 MHz / G what Icom sends. Ours: section 4.1 |
| D6, E6, C8, B8, A8, D3, C3, C6, E7, D8 | | NC | | | C |

### Not on IC521

`SCEN` appears on the p.83 CPU connector with its arrow pointing to the CPU
(`p83 960 470 200 100`) and enters the page's bus, but no ball of IC521 is drawn with that name (it
is the only connector net without an FPGA-side label; its source must be one of the unnamed stubs
of p.83: one of the 27 FPGA balls or IC551 pin 4) [C]. On p.85 it ends on CPU B16 **P1_7 with
R826 47k to 3R3V** (`p85 330 630 160 150`, `p85 480 205 160 170`) (2026-12-07: there is a pull-up).
Our design does not drive it; with nothing driving, R826 makes the CPU read 1 (`pin_map.md`).

## 2. RX ADC: AD9266

| Item | Value | Tag |
|---|---|---|
| Part | AD9266 (16-bit, 20/40/65/80 MSPS grades, 1.8 V AVDD, DRVDD 1.8..3.3 V) | C (photos + datasheet) |
| Speed grade | -65 or -80; 64.512 MSPS needs at least -65 | G |
| Sample clock | TCXO 64.512 MHz -> Q411/Q412 -> IC414 SN74LVC1GU04 -> **IC416 SN65LVDS1** (LVDS) -> ADC CLK+/CLK- (datasheet: "Differential encode clock for PECL, LVDS or 1.8 V CMOS") | C (p.77, p.82) |
| fs | **64.512 MHz** (no divider: register 0x0B default) | C clock / G divider |
| Output | **interleaved CMOS**: 8 pins D1_D0 .. D15_D14 carry two bits each; per sample the odd bit (D1..D15) is presented in the first half of the DCO period and the even bit (D0..D14) in the second | C (datasheet fig. 2, table 8) |
| Output supply | DRVDD = 1.8 V (banks 2/3 are 1.8 V) | C (bank voltage) |
| DCO | data clock output, data valid on both edges, tSKEW (DCO to data) -0.53..+0.72 ns, tPD 1.84..3.90 ns, latency 8 cycles | C (datasheet) |
| DCO alignment | DCO edges sit on the data transitions. Our capture expects DCO delayed by ~1/4 period: AD9266 register **0x17 = 0x86** (DCO delay enabled, 3.92 ns) so the rising edge is mid odd-bit and the falling edge mid even-bit. Who writes it on the real radio is unknown (the IF-DSP owns the SPI) | G |
| Format | offset binary by default (register 0x14[1:0] = 00); `ADC_OFFSET_BINARY` = 1 inverts the MSB | C default / G use |
| Over-range | MODE/OR pin = OR in SPI mode by default (0x2A bit 0 = 1) | C |
| SPI | CSB (pin 4), SCLK/DFS (5), SDIO/PDWN (6); 3-wire, 16-bit instruction (R/W, W1:W0, 13-bit address), MSB first, SCLK up to 25 MHz | C (datasheet) |
| Input | 2 V p-p differential; the front end (HF_FILS, RXS, RXATTS, RXTHRUS) is in the hidden block | C/G |

The block diagram (p.77, `p77 330 150 240 260`) shows between the RX ADC block and the FPGA:
**one bus ADC -> FPGA, one bus FPGA -> ADC, and two single lines FPGA -> ADC**; one bus FPGA ->
TX DAC block; one single line into the FPGA from the clock amplifiers [C for the drawing,
2026-12-07: not "two ADC -> FPGA buses and a bidirectional bus"]. No ball numbers. A bus *to*
the ADC is not explained by CSB / SCLK / SDIO alone [G].

## 3. TX DAC: AD9706

| Item | Value | Tag |
|---|---|---|
| Part | **AD9706BCP** (AD9704/05/06/07 family data sheet; read in Rev. F on 2026-12-07), 12-bit, 175 MSPS, 1.7..3.6 V supplies | C: board marking, user; datasheet |
| Data pins | DB11 (MSB) = pin 27, DB10..DB1 = pins 28..32, 1, 2, 4, 5, 6, DB0 (LSB) = pin 7; pin 3 = DVDD, pins 8 / 9 NC; pin 1 is the top-left corner in the top view (Figure 4): the twelve data pins lie in bit order round that corner. No pull on the data inputs (input current within +-10 µA) | D (Rev. F Table 10, Figure 4, Table 3) |
| Port | 12 balls on the 3.3 V banks 4 + 5 -> **12-bit parallel CMOS, 3.3 V** (DVDD 3.3 V) | C ball count / G bit order: two hypotheses, table below |
| Clock | CLK+ from `DACCLK` = TCXO 64.512 MHz via IC413 (SN74LVC1G04 "AMP", p.77/p.82, R423), single-ended (register 0x02 CLKDIFF = 0 default, or pin mode CMODE = CLKCOM); the FPGA's copy comes via IC412 (T9) | C path / G mode |
| Latch | data latched on the **rising** CLK edge (DCLKPOL = 0 default); **tS 1.6 ns, tH 0.6 ns** over temperature at 3.3 V (1.4 / 0.3 ns at 25 C; corrected 2026-12-07: "1.3 / 0.7 ns" was recalled and is not in Rev. F); logic 1 >= 2.1 V, logic 0 <= 0.9 V; latency 1 clock (DESKEW off) | D (Rev. F Table 3; register 0x02) |
| Rate | 64.512 MS/s, one word per clk_sys; HF TX by direct synthesis below fs/2 | G |
| Format | **unsigned (offset) binary** = SPI register 0x02 DATAFMT default 0, or pin mode with MODE/SDIO tied to DCOM; the RTL converts its two's-complement result (`P_DAC_OFFSET_BINARY` = 1) and sends mid-scale 0x800 while receiving | C default / G board mode |
| Output timing | launched on the rising edge of clk_sys from fast output registers; both converters' clocks come from the same TCXO through matched SN74LVC1G04 gates, so the .sdc constrains DAC_D against clk64 with 1.6 ns setup and 0.7 ns hold (the data sheet's 0.6 ns rounded up) plus 0.5 ns skew each | D numbers / G skew |
| Configuration | PIN/SPI/RESET (pin 17), SLEEP/CSB (25), MODE/SDIO (16), CMODE/SCLK (15) are not FPGA balls. The IF-DSP drives `SCS_DAC` and `DACTLS` (p.81, SHARC flags; also `SCS_ATT`, `SCS_ADC`, `RXATTS`, `RXTHRUS`, `TXFS` on the same bus): `SCS_DAC` = CSB in SPI mode, `DACTLS` probably PIN/SPI/RESET [G] | C nets / G pins |

**DAC bit order: two hypotheses, neither applied as a fact (2026-12-07).** The .qsf keeps the
"design" order; it is not changed on a layout reading. `model/m2_map.py` (`DAC_ORDER`) holds both.

| DAC bit | H-design (in `quartus/ic705_fpga.qsf` today) [G] | H-layout [L] |
|---|---|---|
| DB0..DB7 | R11, T11, R12, T12, R13, T13, T14, T15 | the same |
| DB8 | N15 | R16 |
| DB9 | N16 | P16 |
| DB10 | R16 | N15 |
| DB11 | P16 | N16 |

- H-design: ball names in ascending order per bank, a guess with no evidence [G].
- H-layout: on the layout (p.61, bottom view, `p61 704 461 36 44 2200`, traced ball by ball for
  this file) the three 4-resistor arrays between IC521 and IC401 carry, top to bottom: R493 = N16,
  N15, P16, R16; R492 = T15, T14, T13, R13; R491 = T12, R12, T11, R11 [L]. If the lines stay in
  that order to IC401 (not traced beyond the arrays) and IC401's data pins are in bit order along
  the package (AD9706: DB11 = pin 27 ... DB0 = pin 7, contiguous round the pin-1 corner [D: Rev. F
  Table 10, Figure 4]), the word is R11, T11, R12, T12, R13,
  T13, T14, T15, R16, P16, N15, N16 = DB0..DB11, **or the same sequence reversed** (H-layout-rev:
  N16 = DB0 ... R11 = DB11), depending on IC401's orientation (pin-1 mark not read).
- Which is right is **open**. The listen-only discovery run (M3) cannot settle it: nothing drives
  a DAC input while the FPGA does not, so no ball of the twelve carries information about its bit
  weight. `m2_analyze.dac_report()` checks the premise both share (the twelve balls are quiet) and
  reports the order as undecided. Settling it needs a continuity measurement IC401 pin <-> array
  (owner, power off), IC401's pin-1 mark, or a later bitstream that drives one DAC bit at a time
  into a measured RF output; none of these is planned before M4.
- ADC, for comparison: the arrays R479 / R478 carry T7, R7, T6, R6 / T5, R5, T3, R3 (audit, [L],
  not re-traced here), i.e. the design's order R3..T7 = D1_D0..D15_D14 or its exact reverse. M3
  measures this (`m2_analyze.adc_hypothesis()`: "design", "reversed" or "neither").

**Who configures the converters [C nets, G pins]:** on p.81 the SHARC drives `SCS_ADC`, `SCS_DAC`,
`SCS_ATT` and `DACTLS` (through 22R resistors at the DSP), which go to "MAIN UNIT 3/8 (ADC/DAC)";
`SCS_ADC` also reaches the FPGA (C14). So the **IF-DSP is the SPI master** of the AD9266 and AD9706
serial ports, not the FPGA. Its SPI clock/data are not named on the sheets: our assumption is the
SHARC's SPI port (`RBT_CK_IF`/`RBT_DO_IF`/`RBT_DI_IF`, DPI_P01..P03, which also reach the FPGA) after
boot, bridged by the FPGA to the 1.8 V AD9266 (whose SPI cannot take 3.3 V levels) and wired
directly to the 3.3 V AD9706 inside the hidden block.

## 4. Links to the IF-DSP IC202 (ADSP-21478BBCZ SHARC) and the DV-DSP IC602

Revised 2026-11-22 after the independent review (`docs/review/fable_review.md`, finding #4 =
G1/G2/G3): the first version of this section guessed an FPGA-mastered DSP boot, an I2S + TDM link
set clocked by a 32.256 MHz MCLK and L = I on DFR_RXIF. Icom's own code (the CPU firmware and the
IF-DSP program 3.06, decoded in `sharc.md` and `sharc_core.md`) contradicts all three; the RTL now
follows the code. The old table is kept in 4.2 (struck) for the history.

### 4.1 Clocks generated by the FPGA

| Net | Frequency | Derivation | Tag |
|---|---|---|---|
| FRM | **48 kHz** | clk_sys / 1344 (`timing.v`) | C rate (48000.0f in the DSP program; the CPU's SSIF0 runs 48 kHz frames) |
| BCLK | **3.072 MHz** = 64 fs | clk_sys / 21 (high 11 / low 10 clk_sys cycles) | C: every SPORT has SLEN = 32 and runs 2 slots per frame (SPCTLx below) |
| MCLK | **12.288 MHz** = 256 fs | clk_sys x 4 / 21 in the FPGA PLL (`mclk_gen.v`, ALTPLL c0) | C, see the derivation below |
| DCCLK1_P/N | **static low after reset**; by command word 0xA7 each net low, high, or a clock of clk_sys / n1, n1 = 49 .. 76 (1.3166 .. 0.8488 MHz), N the inverse of P | `dcsync.v` | Corrected 2026-12-07: the earlier 3.072 MHz was **outside the range** of IC1 (TPS62110: 0.8 .. 1.4 MHz, duty 30 .. 90 %) and IC2 / IC3 (ADP2370, FSEL high: 0.8 .. 1.6 MHz, duty 20 .. 55 %) [D]. What Icom sends is unknown [G]; low is the board's own state (100k pull-downs) and a documented mode |
| DCCLK2_P/N | **static low after reset**; by command word 0xA7 each net low, high, or a clock of clk_sys / n2, n2 = 21 .. 23 (3.072 .. 2.805 MHz), N the inverse of P | `dcsync.v` | IC41, IC201, IC501, IC502 (TPS62300): 2.65 .. 3.35 MHz, duty 20 .. 80 % [D]. What Icom sends is unknown [G] |

**MCLK derivation.** MCLK (R537) feeds the SHARC's CLKIN (ball F1), the AK4951 codecs' MCKI and
the DV-DSP (p.81/p.83 nets as in section 1). Two independent pieces of Icom code fix it:

1. **The codecs.** Icom's DSP program writes both AK4951s over TWI (`sharc_core.md` 7.3):
   01h = 01 / 03 (PMPLL = 0, M/S = 0: **EXT slave mode**) and 06h = 0B (CM1-0 = 00, FS3-0 = 1011:
   fs = 48 kHz). In EXT slave mode the AK4951 takes its master clock directly from MCKI and
   CM1-0 = 00 means **MCKI = 256 fs** (AK4951 datasheet 014008541-E-01, tables 3, 12 and 13). With
   fs = 48 kHz: MCLK = 12.288 MHz, synchronous with LRCK = FRM (the datasheet requires this; the
   phase is free) [C].
2. **The SHARC PLL.** `FUN_sw_001274fe` programs PMCTL (ADSP-214xx HWR, table A-3) in the ADI
   sequence: PLLD = 00 + DIVEN; PLLBP + INDIV; clear PLLBP; then `PMCTL = (PMCTL & ~0x140) | 0x8014`
   (PLLBP, **PLLM = 20**, INDIV = 0, PLLD bit 6 = 0); clear PLLBP; clear PLLD (bits 7..6 = 00 =
   **/2**) and EPCKR; PMCTL1 = 0x8382D. The HWR's VCO table gives VCO = 2 x PLLM x CLKIN with
   INDIV = 0, and CCLK = VCO / PLLD:

   | CLKIN | VCO | CCLK | boot CCLK (CLK_CFG = 10: 16x) |
   |---|---|---|---|
   | 12.288 MHz (this design) | 491.52 MHz | **245.76 MHz** | 196.6 MHz |
   | 32.256 MHz (the old design) | 1290 MHz | 645 MHz | 516 MHz |

   The ADSP-21478 grades end well below 645 MHz (I recall 266/300 MHz from the data sheet, which
   is not in the repo [G for the exact limits]), so 32.256 MHz is impossible; 12.288 MHz gives
   the 245.76 MHz the emulator already assumes [C decode]. The TWI prescaler (TWIMITR PRESCALE = 20)
   would want PCLK = CCLK / 2 = 200 MHz for an exact 10 MHz reference; at 122.88 MHz the
   I2C clock is simply slower (30.7 instead of 50 kHz), so it does not contradict this.
3. **From the TCXO.** 64.512 MHz / 12.288 MHz = 21/4 is not an integer, so no counter can make
   MCLK; a fractional divider would put a 15.5 ns step of jitter on CLKIN and MCKI. The design
   uses one Cyclone 10 LP PLL (c0 = 4/21 of the T9 clock; Quartus picks M/N/C). BCLK and FRM stay
   integer divisions of clk_sys (21, 1344): in frequency FRM = MCLK / 256 and BCLK = MCLK / 4,
   with a fixed (unspecified) phase after lock. Whether the stock FPGA also uses a PLL is not
   known; the frequencies are what the code requires.

### 4.2 Data links (as implemented, 2026-11-22)

Every link is one **I2S frame per FRM with two 32-bit slots on BCLK**: FRM low = L, the MSB one
BCLK after the FRM edge, data changing on the falling BCLK edge (`dsp_links.v`). [C: all eight
SPORTs have SPCTL OPMODE = 1 with LAFS = 0 (I2S), L_FIRST = 1 (left first), SLEN = 31 (32 bits),
and are clock/frame slaves of DAI_P04 = BCLK / DAI_P14 = FRM (`sharc.md` 5); HWR table A-84.]
There is no TDM and no MCLK-clocked fast link.

| Net | Dir | Slot L (bits 31..8 / 7..0) | Slot R (bits 31..8 / 7..0) | Tag |
|---|---|---|---|---|
| DFR_RXIF (SP4A) | FPGA -> DSP | **Q** / status byte | **I** / 0 | C order and layout |
| DFR_SCIF (SP3A) | FPGA -> DSP | scope x0 = Q0 / y1[23:16] | scope y0 = I0 / y1[15:8] | C |
| DFR_WFM (SP4B) | FPGA -> DSP | **FM discriminator audio** / level byte | scope x1 = Q1 / y1[7:0] | C usage, G scale |
| DFX_TXIF (SP2A) | DSP -> FPGA | one component of the TX baseband | the other | C layout, C order (L = Q, R = I) |

- **RX** (`ddc.v` -> `dsp_links.v`): main receiver complex baseband at 48 kS/s, 24-bit two's
  complement, centre = the FP-link frequency.
- **Status nibbles** (DFR_RXIF L bits 7..0): byte = {index[3:0], nibble[3:0]}. Icom's loop at
  0x12581b assembles index 0..5 into bits 23-4i..20-4i of a 24-bit word (MSB nibble first); a
  byte with index >= 6 makes it publish the word / 2^24 to DM 0xB2954 [C]. The only readers of
  0xB2954 are in the program's WFM branch (0x12b235 scales it by 0.447 into a 4-sample block;
  FUN_sw_0012bdd9 adds 1e-7 and takes a log), so it is probably a wide-FM level [G]. We send the
  smoothed WFM magnitude (`wfm_rx.v` lvl24) as the word, cycling index 0..5 then 0xF0 (7 frames).
  The emulator sends 0; its WFM audio works with that, so the real meaning stays open.
- **Scope** (`scope_ddc.v`, `scope_link.v`): per frame two complex 24-bit pairs (x = Q, y = I):
  sample 0 = (SCIF L, SCIF R), sample 1 = (WFM R, the three low bytes). (7FFFFF, 7FFFFF) =
  trigger (the DSP FFTs the 2048 samples before it), (800000, 800000) = filler; data are clamped
  to +-7FFFFE so they never alias a control pair [C protocol]. The rate is **fs = 3.072 MHz / D**,
  D = trunc(1536 / span_kHz) snooped from opcode 0x31 bits 8..0 [C: the rate the DSP assumes].
  Sender scheme [G, the emulator's]: periods of 1600 frames (1/30 s); for D >= 50 (fs <= 61.44
  kHz) a continuous stream with a trigger after the period's last sample, otherwise a burst of
  2048 contiguous samples captured at the period start, sent at 2 pairs per frame (21.3 ms), one
  trigger, then filler. Hidden scope (0x30 bit 1): filler only. Restart on a new D, a hidden
  change or 0x30 bit 2.
- **Scope gain**: the decimator is CIC5 /21 (to 3.072 MS/s) followed by a **CIC10 /D** normalised
  by a whole-bit shift S = round(10 log2 D) (ROM `sc_shift.hex`). Its gain D^10 / 2^S leaves the
  residual 6.02 dB x (10 log2 D - S), which is exactly what the DSP takes out: it computes
  `(0x31 bits 15..9) - 18 - 10 log2 D` (0x126cec, 33.219 x log10 D) and adds 6.0206 dB x that to
  every bin (0x12c5ad) [C for the DSP side]. The CPU sends bits 15..9 = round(10 log2 D) + 18, so
  the displayed level is flat over the span. That the real FPGA's decimator is a 10th-order CIC
  is our reading of this D^10 law [G]; its passband droop (the DSP equalises the outer bins with
  a D-dependent table at 0xB863E for the real filter) is not matched.
- **WFM** (`wfm_rx.v`): WFM DDC (CIC5 /42 + FIR 128 /4 -> 384 kS/s), serial CORDIC (18
  iterations) phase, phase difference -> audio18 = dphase24 x 0.02 (so +-75 kHz = +-0.5 FS after
  the filter [G], as the emulator), FIR 256 taps /8 (15 kHz low-pass, 80 dB at 24 kHz) to 48 kS/s.
  The FIR's second rail smooths the CORDIC magnitude: level byte = clamp(16 log2|z| - 112) with a
  4-bit mantissa (0.376 dB per step) [G scale; the DSP flags level/255 < 0.998]. No de-emphasis
  (the DSP's FUN_sw_0012bdd9 filters the audio; whether that is the de-emphasis is not known).
- **RDS** (OWN19, 2026-12-18, `wfm_rx.v` rd_*): the discriminator output (MPX) x exp(-j 2 pi 19 n / 128) (57 kHz; table
  `rds_lut.hex`, product >>> 17), FIR 256 /8 (`coef_rd.hex`, 2.5 / 8 kHz) x 2^8 -> 48 kS/s complex 24 bit. While opcode 22 byte 2
  is 0x0F (WFM) `ic705_core.v` sends it on DFR_RXIF instead of the receiver IQ (status nibbles unchanged). `docs/WFM_RDS.md`.
- **TX** (`dsp_links.v` -> `duc.v`): 48 kS/s complex baseband, 24-bit in bits 31..8 (the ISR
  writes x 0.99 x 2^31 masked to 0xFFFFFF00 [C]). Full scale: Icom's FM key-down carrier has L and
  R at -15 dBFS each, |z| = 0.25 [C by run], so the DUC takes sat18(in >>> 4): |z| = 0.25 of the
  link = 18-bit full scale = full DAC drive (-2.65 dBFS DAC carrier). **L = Q, R = I** [C by run,
  2026-11-23, `tools/diag/tx_apc_probe.py`]: with Icom's program a 1 kHz MIC tone in USB comes out
  as R + jL rotating at +1000.0 Hz (the -1 kHz bin empty), in LSB at -1000.0 Hz, RTTY / CW / FM
  keys a carrier at 0 Hz. So the program uses the same convention as DFR_RXIF (L = Q, R = I,
  proven on RX), and the DUC's I cos - Q sin puts USB above the carrier. Read as L = I the
  emulator transmitted every SSB signal on the wrong sideband until then.

Old table (first version, superseded; kept for the history): ~~DFR_RXIF L = I / R = Q, bit 0 =
ADC OR; DFR_SCIF 21 x 32-bit TDM slots on MCLK = 32.256 MHz at 1.008 MS/s; DFR_WFM 384 kS/s IQ in
TDM slots 0..7; DFX_TXIF L = I, |z| = 1 = full scale~~.

Block-diagram names (p.77): `DFR_RSSI/DFR_RXIF/STAT/DONE` (FPGA -> IF-DSP), `CFG/FPRES/DFX_AGC`
(IF-DSP -> FPGA). Only DFR_RXIF/SCIF/WFM, DFX_TXIF exist as nets on p.81/p.83 [C].

### 4.2a What Icom's IF-DSP program expects on these links (2026-11-22) [C unless marked]

The findings below are the evidence 4.2 is built on (from running and reading the stock IF-DSP
program 3.06 on the emulator's SHARC model, `docs/research/sharc_core.md` section 6). They are
implemented in the RTL since the revision of 2026-11-22.

- **One frame for everything.** All eight SPORTs are clock/frame slaves of DAI_P04 (BCLK) and
  DAI_P14 (FRM) with the same SPCTL (OPMODE stereo, 32-bit slots, data left-justified, 24 bits
  used): every link is 2 x 32-bit slots per FRM period. There is no TDM and no MCLK-clocked fast
  link on the DAI side [C: SPCTL0..7 = 0x004D89F1 / 0x017D89F1 / 0x037D89F1 / 0x024D89F1, SRU
  routing]. The program treats the frame rate as 48 kHz (48000.0f in the code; the receive audio
  and pitches come out right at 48 kHz in the emulator [C by run]).
- **DFR_RXIF** (DAI_P01 -> SPORT4 A): L = **Q**, R = **I** (not L = I), 24-bit two's complement in
  bits 31..8. **Bits 7..0 of L carry a status side channel**: bits 7..4 = field index 0..5,
  bits 3..0 = a nibble; the DSP assembles the six nibbles into a 24-bit word (DM 0xB29B5,
  loop at 0x12581b) and publishes it on an index >= 6. Its meaning is not decoded [G: a level].
- **DFR_SCIF** (DAI_P07 -> SPORT3 A) **together with the R slot of DFR_WFM** (DAI_P06 -> SPORT4 B):
  two complex 24-bit scope samples per frame (96 kS/s of link capacity):

  | slot | bits 31..8 | bits 7..0 |
  |---|---|---|
  | SCIF L | Q0 | I1[23:16] |
  | SCIF R | I0 | I1[15:8] |
  | WFM R | Q1 | I1[7:0] |

  Control pairs (both values of a sample): (0x7FFFFF, 0x7FFFFF) = **trigger**: the DSP FFTs the
  2048 samples sent before it; (0x800000, 0x800000) = **filler** (no sample); 3200 consecutive
  fillers (1/30 s) also act as a trigger. The DSP sweeps on every trigger (FAST), every 3rd (MID)
  or every 7th (SLOW).
- **Scope sample rate**: the DSP assumes **fs = 3.072 MHz / D, D = trunc(1536 / span_kHz)**, the
  value the CPU sends in opcode 0x31 bits 8..0 (and that the FPGA can snoop): ±2.5 kHz -> D = 307,
  10.006 kHz; ±25 kHz -> D = 30, 102.4 kHz; span 1000 kHz (±500 kHz) -> D = 1, 3.072 MHz; span
  500 kHz -> D = 3, 1.024 MHz. The centre is RF + the 0x12 offset (the DSP does not shift it;
  it only equalises the outer 2 x 512 bins for the FPGA's decimation-filter droop as a function
  of D and the offset, FUN_sw_0012c2a1 — so the real FPGA decimates by D with a filter whose droop
  table is in the DSP at 0xB863E).
- **DFR_WFM L** (SPORT4 B L): the FPGA's **wide-FM discriminator output**, bits 31..8 = 48 kHz
  audio, bits 7..0 = an unsigned level / 255 (the DSP flags it below 0.998) [C]. The R slot
  belongs to the scope. Not a 384 kS/s IQ TDM stream.
- **DFX_TXIF** (SPORT2 A -> DAI_P03): L/R = the two components of the 48 kHz complex TX baseband,
  24-bit. An FM carrier has L and R at −15 dBFS each, i.e. |z| = 0.25 of full scale; L = Q, R = I (4.2, by an SSB run).
- Other DAI links in the same frame: DAR_MIC1 (SPORT3 B, only the **R** slot is used: the MIC),
  DAR_MIC2 (SPORT0 A: R = USB MOD from the PCM2901 via IC301, L = BT [G]), DAX_DET2 (SPORT1 A:
  R = USB AF to IC301/PCM2901), DDR_DVO (SPORT5 A, L/R), DCR_PLAY (SPORT5 B, L/R), DAX_DET1 to the
  speaker codec (SPORT2 B, L only, R = 0), DCX_LAN/FMT/REC (SPORT6 A/6 B/7 B) and DDX_DVI
  (SPORT7 A).
- The CPU-command snoop list of 4.4 is confirmed for the scope: 0x12 (centre offset), 0x30 (span,
  SPEED bits 4..3, hidden bit 1, restart bit 2, sequence 23..20) and 0x31 (D, `round(10 log2 D) +
  18` in bits 15..9, bit 16 = D == 1); the DSP itself also receives them.

### 4.3 DSP boot and SPI routing (RBT_*) (revised 2026-11-22)

Facts [C] (`sharc.md` section 3, `re/fwmap/decomp/part_016.c`):
- The CPU configures the FPGA (section 6), then boots the DV-DSP (`FUN_2011d328`) and the IF-DSP
  (`FUN_2011d3e0`). Before each step it sends the FPGA a control word on RSPI3:
  `FUN_20119520(mode, flag)` writes the bytes `02 00 00 (flag << 7 | (mode & 3) << 4)`, i.e.
  `02 00 00 30` = (3,0) before the DV-DSP boot, `02 00 00 10` = (1,0) before the IF-DSP boot,
  `02 00 00 a0` = (2,1) after it.
- **IF-DSP boot is driven by the CPU, not by the FPGA.** The SHARC is strapped for SPI-slave boot
  (BOOT_CFG2..0 = 000). After (1,0) the CPU writes `03 04 00 08` on RSPI4 (a READ of IC553 at
  0x040008, behind the 8-byte version tag), releases DRESD, waits 500 ms, then clocks the flash
  with RSPI4 + DMA (MOSI = FF). The flash SO must reach the SHARC's SPI-slave MOSI (RBT_DO_IF =
  DPI_P01) with the CPU's clock and chip select; the boot ROM samples LSB first, which is why
  region 1 is stored bit-reversed. The CPU then waits for HSK1 low, returns its RSPI4 pins to GPIO
  (`FUN_2011d128`), sends (2,1) and waits for HSK1 high.
- **Region 2 is read by the SHARC itself**, as SPI master on the same DPI pins (SRU2 in
  `FUN_sw_0012d897`: SPICTL 0x1306/0x41306, SPIBAUD 10, `03` + 24-bit address = bswap32(index)
  + 0x80008, chip select FLAG8 = AMI ADDR0 = RBT_CS_IF).
- The FPGA has 22R source resistors on RBT_CS/RBT_CK/RBT_DO, on RBT_CK_IF/RBT_CS_IF/RBT_DO_IF and
  on RBT_DI_DV: it is the driver of those nets whenever it routes into them.

Our design (`boot_ctrl.v`): a **router selected by the snooped control word** (mode = bits 5..4
of a `02` word, `cmd_snoop.v`); the FPGA never masters the flash [G for the per-mode wiring, C for
what each mode must achieve]:

| mode | after | flash side RBT_CS/CK/DO | IF-DSP side | other |
|---|---|---|---|---|
| 0 | reset | released (CPU owns IC553: configuration, SD updater) | released | |
| 1 | (1,0) | **input only** (the CPU drives) | RBT_CS_IF = RBT_CS, RBT_CK_IF = RBT_CK, RBT_DO_IF = flash SO | |
| 2 | (2,1) | driven: = RBT_CS_IF / RBT_CK_IF / RBT_DO_IF (SHARC master) | released; RBT_DI_IF = flash SO | AD9266 bridge while SCS_ADC is low |
| 3 | (3,0) | driven: = RBT_CS_DV / RBT_CK_DV / RBT_DO_DV | released | RBT_DI_DV = flash SO |

**Release of the IF side in route 1 (2026-12-08).** ICOM's program 3.06 enables its SPI-master
pins (RBT_DO_IF / CK_IF / CS_IF) early in its init (12cde1, before HSK1 low at 128bbe,
dsp/CONVERTERS.md 2.3) while the CPU keeps clocking in route 1 until it sees HSK1 low (stock: the
CPU counted 0x2d240 bytes against a stream of about 0x233f0, i.e. ~10 000 words = ~20 ms more).
What ICOM's FPGA does in that window is **not in any document or trace** we have; HSK1 does not
reach the FPGA and RBT_CS rises only after HSK1 low, so neither can be the release. Ours follows the
ADI loader stream (sharc.md 2, r1ldr.py) and lets go at the first RBT_CK low after the last
FINAL_INIT word (before the kernel has jumped into the program), at once on anything it cannot
follow, and drives only after RBT_CS has gone low in this route (`boot_ctrl.v`; `sim/test_link.py`:
no overlap with the SHARC's master pins, stream intact, 1 MHz and 16 MHz boot clocks, unknown-tag
fail-safe, route 1 without a stream). RBT_DI_IF stays an output in every route: the SHARC never
drives it (slave boot SPICTL 0x4D22 sets DMISO [D HWR table 24-9]; ICOM's master mode makes DPI_P02
SPI_MISO_I).

The routed paths are combinational pad-to-pad paths (a pass-through must not add a clk_sys of
latency to an SPI loop). The DSP's own 0x02 words seen in operation (`020001a2..a6`, `dsp_mock.md`)
decode to mode 2 / flag 1 as well, i.e. they keep the post-boot routing; the real FPGA might use a
separate select, which is not visible on the nets [G]. In mode 2, while `SCS_ADC` is low, the
SHARC's SPI goes to the 1.8 V AD9266 port instead (16-bit instruction, SDIO turned around after
it for a read, returned on RBT_DI_IF).

### 4.4 CPU command-bus taps

`DSPCS`/`DSPCK`/`DSPR` carry the CPU's commands to the IF-DSP: big-endian 32-bit words, MSB first,
opcode in bits 31..24 (`dsp_mock.md` §4, `rspi2.c`) [C]. The FPGA listens only (it cannot see
`DSPX`).

**Framing (corrected 2026-12-08, after the radio run `out/radio2/fpga_own.txt`):** the RZ/A1H's
RSPI3 is set up with SPCMD0 = 0xE70C (stock FUN_20119304, diag `df_rspi3_setup()`, `dsplink.c`):
8-bit frames, mode 0, 2 Mbit/s, SSLKP = 0, so **DSPCS goes high between the four bytes of every
word** (about 0.53 us: SPND = 1 RSPCK + 2 P1 cycles) and stays high at least 5 us between words
(dsplink.c `gap(5)`; stock about 20 us) [C code; the SSLKP bit position (SPCMD bit 7) is from the
RSPI register layout, the RZ/A1H hardware manual is not in the repo]. ICOM's SHARC takes the same
link as 8-bit SPIB words (SPICTLB WL = 8 bits, CPHASE 0, which needs the select toggled per word).
Our first snooper cleared its bit counter whenever DSPCS was high and so **never decoded a word on
the radio**: the routing mode stayed 0, the SHARC never got its boot stream, HSK0 / HSK1 sat at
their pull-ups, and `run ifdsp` failed with "HSK0 stays high". Now (`cmd_snoop.v`) the bit counter
runs across the byte frames and restarts only after DSPCS was high for 2.48 us (P_SNOOP_IDLE) or
when a frame ends inside a byte; one 32-bit frame per word still works (`sim/test_link.py`).
Sample on DSPCK rising, word after the 32nd bit. It keeps:

| opcode | use in our design | Tag |
|---|---|---|
| 0x00 | bit 23 = TX: decoded, but **with TX_EN = 0 (the synthesised design) it reaches neither the DAC (constant mid-scale) nor `AMS` (low)**: transmit ban | C bit (fpga_scope.md §9) / G use |
| 0x02 | FPGA control: bits 5..4 = routing mode, bit 7 = flag (4.3) | C word / G meaning |
| 0x12 | scope centre offset, signed 24-bit Hz -> scope NCO = FP frequency + offset | C word / G use |
| 0x13 | dial frequency in 100 Hz units -> `HF_FILS` = 1 below 25 MHz (direct sampling) | C word / G use |
| 0x22 | demodulator byte 1 (0x0a = AM) -> `AMS` | C word / G use |
| 0x30 | scope: bit 1 hidden (filler only), bit 2 restart; span bits 17..8 (kept, unused) | C word |
| 0x31 | scope: D = bits 8..0 -> CIC10 decimation and the link mode | C word |

`HSK0` (DSP reply ready) and `PSVS` are inputs that the design only registers (status) [G].

### 4.5 SPI_DS_I in route 1, the option word A8 and the debug read-out A9 (2026-12-08)

**SPI_DS_I (RBT_CS_IF).**
- *Radio result.* The second radio run (da4ccd7c, `out/radio2/log_fpga_own2.txt`) streamed 0x40000
  bytes with 0 HSK0 pauses and HSK1 high: the SHARC never started (ICOM's FPGA: 25 pauses, HSK1
  low at 0x2d240).
- *The rule.* ADSP-214xx HWR 24-14 [D]: "for SPI slave boot SPI_DS_I should only be asserted after
  RESETOUT has deasserted". RESETOUT comes 4096 CLKIN = 333 us after RESET [D DS tCORERST].
- *What da4ccd7c did.* It passed RBT_CS to RBT_CS_IF unchanged. The CPU holds RBT_CS low from its
  READ command on, i.e. from before DRESD rises.
- *Hypothesis.* With the HWR rule enforced, `sim/test_link.py` reproduces the radio log line for
  line. That this rule is what stopped the real SHARC is a hypothesis, the only one found that
  fits; the read-out below shows it on the next run.
- *Now (default).* RBT_CS_IF is held high through the command and the reset wait. It follows
  RBT_CS only after RBT_CK has been quiet for 420 us after the command (`P_DS_QUIET`): between
  RESETOUT (333 us) and the CPU's first data clock (500 us after DRESD: stock FUN_2011d3e0, diag
  `ifdsp_stream`, `mb_sharc_ram`). A CPU that clocks earlier gets no boot, never a fight.

**Option word A8** (RSPI3, our own; strict commit: exactly 32 bits between idle gaps, like A7):
`A8 00 00 oo`. Bit 0 = 1 passes RBT_CS straight through (the da4ccd7c behaviour); reset value 0.
Send it only to our own bitstream; ICOM's FPGA was never asked what A8 means to it.

**Debug read-out A9** (`rtl/dbg_port.v`). The framing of the M2 discovery read-out
(M2_DISCOVERY 5; `main/diag/m_boot_glue.h` `disc_frame()` / `disc_word_in()` unchanged, magic 0xA9
instead of 0xA7):
- DSPCK P3_0 / DSPCS P3_1 / DSPR P3_2 as port outputs, bit-banged (CK idle low, CS idle high,
  RSPI3 off).
- FRM P2_9 as a port input (SSIF0 off).
- Frame: CS low, `A9`, `{0, addr}`, then 32 x n clocks. The words come MSB first on FRM, valid while
  DSPCK is low before each rise.
- Only an A9 frame ever drives FRM; outside one, FRM is the 48 kHz frame clock (a read disturbs it).
- **When.** Read while the FPGA is still configured: in `t_ifdsp` after `dl_off()` and before
  `dsp_end()` (which pulls nCONFIG low and loses everything). Read twice: counters can tear by one.

| addr | content |
|---|---|
| 0 | ID 0x705DF0D1 |
| 1 | VERSION 0x46440308 |
| 2 | DC-DC word (dc_cfg, 0 = sync outputs low) |
| 3 | last committed command word |
| 4 | [31:16] words committed, [4] TX bit, [3] 02 flag, [1:0] **route** (0 none, 1 SHARC boot, 2 run, 3 DV boot) |
| 5 | [31:16] dropped word frames (not a clean 32-bit word), [7:0] A8 options |
| 6 | [31:16] DSPCS falling edges, [15:0] DSPCK rises with DSPCS low |
| 7 | route-1 follower: [31:28] route-1 entries, [27:25] release reason (0 none, 1 end of FINAL_INIT, 2 RBT_CS released, 3 unknown tag, 4 COUNT, 5 word limit), [24:22] phase (0 command, 1 kernel, 2..4 header, 5 payload), [21] RBT_CS seen low, [20] SPI_DS_I asserted, [19] last word, [18] released, [17] FINAL_INIT reached, [16] A8 bit 0, [15:0] 32-bit words seen (incl. the command) |
| 8 | RBT_CK rising edges with RBT_CS low in route 1 |
| 9 | [31:16] RBT_CS falling, [15:0] rising edges in route 1 |
| 10 | the CPU's command as seen on RBT_DO (expect 03040008; the RAM boot: 00000000) |
| 11 | first stream word as the SHARC takes it, LSB first (ICOM 3.06: 000000A5) |
| 12, 13 | last loader header TAG, COUNT |
| 14 | MCLK rising edges since reset (12.288 MHz: two reads 1 s apart differ by ~12.29 M) |
| 15 | live pins: [13] PLL locked, [12] IF side driven, [11] flash side driven, [10] RBT_CS, [9] RBT_CK, [8] RBT_DI, [7] HSK0, [6] PSVS, [5] SCS_ADC, [4] DSPCS, [3] DSPCK, [2] DSPR, [1:0] route |

Registers 7..13 hold the last route-1 session until route 1 is entered again.

Receive path (added 2026-12-08, fourth pass; read with `disc_frame(0xA9, 16, 0, w, 16)`):

| addr | content |
|---|---|
| 16 | last FP-link word from the sub-CPU (bits 29..0 = Hz; expect 006BF0D0 at 7.074 MHz) |
| 17 | [31:16] good FP frames, [15:0] bad FP frames (STB with a bit count != 32) |
| 18 | NCO phase increment in use (`hz2inc`) |
| 19 | ADC samples into the DDC since reset (64.512 M / s) |
| 20 | [31:16] ADC max, [15:0] ADC min (16-bit two's complement) over the last 16.3 ms window |
| 21 | [31:16] ADC FIFO re-syncs, [15:0] samples with OR set |
| 22 | DCO periods counted in clk_sys (64.512 M / s if the DCO runs) |
| 23 | DDC outputs (48 000 / s) |
| 24, 25 | peak \|I\|, \|Q\| of the DDC output over the last window (24-bit; full scale 8 388 607) |
| 26, 27 | last DDC output I, Q (24-bit two's complement) |
| 28 | [31:24] WFM level byte (DFR_WFM low byte), [23:0] level word |
| 29 | [31] HF_FILS, [23:0] dial / 100 Hz from word 13 |
| 30 | tuning frequency in use (Hz) |
| 31 | [31] tuned from word 13 (no FP frame seen), [30] an FP frame was seen, [15:8] demodulator byte, [7:0] scope D |

**Test pattern (A8 bits 1..3, our bitstream only).**
- Bit 1: DFR_RXIF carries an internal complex tone instead of the DDC output. I = cos, Q = sin,
  48 samples per period, so +1000 Hz exactly (a 1000 Hz tone in USB). One sample per FRM, made from
  our own frame counter: it is independent of the ADC, the DDC and the tuning.
- Bit 2: conjugate, -1000 Hz (LSB side).
- Bit 3: -62.1 dBFS per component instead of -20.0 dBFS.

| Word | Pattern |
|---|---|
| `A8 00 00 02` | +1 kHz at -20 dBFS |
| `A8 00 00 0A` | +1 kHz at -62 dBFS, about ICOM's S9 |
| `A8 00 00 06` | LSB side |
| `A8 00 00 00` | off |

Bit 0 stays the SPI_DS_I pass-through option and must remain 0. Checked in `test_top.py`:
+1000.0 Hz at -20.00 dBFS, -1000.0 Hz at -62.14 dBFS.

**Sixth pass (2026-12-08, revision 4, VERSION 0x46440408): more A8 bits, the frame hold, words 32..40
and the raw ADC snapshot 64..95.**

A8 word `A8 00 cc oo`:

| Bits | Meaning |
|---|---|
| 0 | SPI_DS_I pass-through (keep 0) |
| 1 / 2 / 3 | test pattern on DFR_RXIF / conjugate (-1000 Hz) / -62.1 dBFS instead of -20 dBFS |
| 4 | pattern as a REAL tone (I = cos, Q = 0): +-1000 Hz at -26 dBFS each; immune to an L / R swap |
| 5 / 6 | ADC format manual / value (1 = offset binary, 0 = two's complement); 0 = automatic |
| 9..8 (cc bits 1..0) | ADC pair mode: 0 = (R(k), F(k)) (default), 1 = (F(k), R(k+1)), 2 = (R(k), F(k-1)), 3 = (F(k), R(k)); R / F = pin value at the rising / falling DCO edge, sample = (odd bits, even bits) |

ADC format: automatic per 4096 samples from D15 / D14 (adc_capture.v); x = 0 until the first
decision after reset. ICOM's DSP writes register 0x14 = 0x81 (two's complement) and 0x17 = 00 (no
DCO delay) [I, dsp/CONVERTERS.md 8.3].

Frame hold: from the 8th DSPCK bit of an A9 frame until DSPCS rises, the frame counters stop, so
BCLK, FRM and the link data stand still; FRM is borrowed only inside that time. No SPORT or codec
sees an FS edge from the read-out.

| addr | content |
|---|---|
| 32 | [31:16] raw ADC bits that toggled between consecutive samples (last window), [15:0] last raw sample (before the format conversion) |
| 33 | [31:16] raw bits seen 1, [15:0] raw bits always 1 (last window) |
| 34 | [31] ADC format in use (1 = offset binary), [30] manual (A8 bit 5), [29] decided, [12:0] samples with D15 != D14 in the last 4096 |
| 35 | DFR_RXIF frames sent since reset (48 000 / s while not held) |
| 36, 37 | last DFR_RXIF L word ({Q, status}), R word ({I, 00}) as loaded into the serialiser |
| 38, 39 | peak \|I\| (R slot), \|Q\| (L slot) sent on DFR_RXIF over the last window (24-bit) |
| 40 | [31:16] A9 read frames since configuration, [15:0] frame holds |
| 64..95 | raw ADC snapshot: the 64 samples before this read's hold, oldest first; word 64 + j = {sample 2j, sample 2j + 1}, 16-bit raw (pair mode as set) |

**Tuning fallback.** While no FP-link frame has arrived since configuration, the NCO takes the dial
frequency from word 13 (dial / 100 Hz). This applies only from 30 kHz to 30 MHz, on HF direct
sampling, where the DDC frequency is the dial. The first FP frame takes over for good.

## 5. FP link from the sub CPU (STM32L051 USART1, synchronous)

From the sub firmware (E 1.40, init at 0x080025ea, TX ISR at 0x0800285c) [C]:
- USART1 CR2 = CLKEN | LBCL (CPOL = 0, CPHA = 0, LSB first), CR1 = UE | TE | TXEIE | OVER8, 8 data
  bits, BRR = 0x10. With CPOL = CPHA = 0, data is stable at the **rising** FP_CLK edge; 8 clock
  pulses per byte (LBCL = 1 adds the last bit's pulse); start/stop bits have no clock.
- A frame is **4 bytes** (the ISR stops after 4, then enables TCIE); at TC the firmware raises
  `FP_STB` (PA10). The bytes are a big-endian 32-bit word, each byte LSB first on the wire. The
  builder clears bits 31 and 30 of the first byte in the path seen (flags) [C].
- Word bits 29..0 = **frequency in Hz the DDC must tune to** = the RF on direct sampling, the IF
  alias on the converted bands (`fpga_scope.md` §3: 7 074 000, 25 162 000 ...) [C].
- Captured from the emulator (`RZA1H_DEBUG=fplink`, local emulator logs) and
  used as test vectors: `00 6b f0 d0` (7 074 000), `00 6b f0 da`, `00 6b f4 b8`, `00 d7 26 20`
  (14 100 000), `01 41 f5 e0` (21 100 000), `01 7f f1 10` (25 162 000), `01 7f f1 74`,
  `01 80 21 e4`, `01 81 77 b0`, `01 82 fe 50`, `01 87 92 30`, `00 6c 56 60`, `00 d6 c0 90`,
  `00 00 00 00`.

Our receiver: 2-FF synchronisers into clk_sys (FP_CLK is <= 2 MHz), shift on FP_CLK rising
LSB first per byte, latch on FP_STB rising when exactly 32 bits arrived, then phase increment
`inc = (f * K + 2^23) >> 24` with `K = round(2^56 / fs)` (bit-serial multiply, 32 clocks).

## 6. Configuration and the flash IC553 (IS25LP016D, 2 MiB)

| Item | Value | Tag |
|---|---|---|
| Scheme | passive serial, MSEL = 100 (wiring C `p83 515 640 220 125`; 100 = passive serial, fast POR [D: HB Table 44]; timing for a loader: M2_DISCOVERY 2.7); nCONFIG/nSTATUS/CONF_DONE on CPU P2_2/P2_3/P2_7; DCLK/DATA0 shared with RSPI4. Since 2026-12-07 `quartus/ic705_fpga.qsf` states the scheme, so the fit no longer makes DCLK (H1) an output after configuration | C / D |
| Flow | CPU: nCONFIG low, wait nSTATUS, flash read `03` at **0x180008**, nCONFIG high, stream **512 KiB** (RSPI4 + DMAC ch1), poll CONF_DONE, 3 s timeout (`FUN_2011d1d4`) | C |
| Flash layout (updater table 0x202e2218) | `{0, 0x40000, 0x80000, 0x180000, 0x200000}`: r0 DV-DSP (C55x boot tables), r1 IF-DSP program ("3.06"), r2 IF-DSP data, **r3 FPGA** (tag "30001010" = "FPGA 3.00" at 0x180000, bitstream from 0x180008) | C |
| Stock bitstream | 0x180008 .. 0x1D5294 = 348 812 bytes, then 0xFF; zlib squeezes it only to 0.67, so it is **compressed** (an uncompressed 10CL025 image is ~ 0.72 MB) | C (size, entropy) |
| Consequence | our .rbf must be built with **bitstream compression on** and be <= 512 KiB - 8 bytes so it fits region 3 behind the tag; the CPU always clocks 512 KiB, the surplus 0xFF after CONF_DONE is ignored | C requirement |

## 7. Sample rates and formats inside the design

| Path | Chain | Out rate | Width |
|---|---|---|---|
| ADC | 8-pin DDR capture on DCO -> 4-deep async FIFO -> clk_sys | 64.512 MS/s | 16 |
| RX DDC | NCO (32-bit phase, 18-bit sin/cos) x ADC -> CIC N=5 R=168 (rounded) -> compensating FIR 256 taps ↓8 | 48 kS/s | 24 out (18-bit FIR input) |
| Scope DDC | NCO (FP + 0x12) -> CIC N=5 R=21 -> 3.072 MS/s -> CIC N=10 R=D (1..320, from 0x31), shift round(10 log2 D) | 3.072 MHz / D | 24, clamped to +-7FFFFE |
| Scope link | 2048-sample FIFO (M9K), 1600-frame periods, burst for D < 50, stream for D >= 50 | 2 pairs / frame | 24 + 24 |
| WFM DDC | NCO -> CIC N=5 R=42 -> FIR 128 taps ↓4 | 384 kS/s | 16 |
| WFM audio | CORDIC (18 it.) phase difference x 0.02 -> FIR 256 taps ↓8 (15 kHz); magnitude on the second rail | 48 kS/s | 24 audio, 24 level, 8 level byte |
| TX DUC | I2S in 48 kS/s, sat18(x >>> 4) -> FIR 256 taps ↑8 -> CIC N=5 R=168 ↑ -> NCO mixer (I cos - Q sin) | 64.512 MS/s | 12 to the DAC |

All in `fpga/rtl/ic705_params.vh`. The CIC5 decimators round their output (a floor left a
-0.5 LSB DC offset at the centre of the RX and scope spectra, review G7).

## 8. Open questions

1. Bit order of the AD9706 on the 12 balls (two hypotheses, section 3) and of the AD9266 on
   R3..T7; which of J1/J2/N1/P1/P2 is which (N1 added 2026-12-07); whether the AD9706 runs in pin or SPI mode (DACTLS). Needs continuity measurements.
2. Link contents still guessed (4.2) (DFX_TXIF slot order settled 2026-11-23: L = Q, R = I); the meaning of the DFR_RXIF status word (we send the WFM level); the WFM level byte's
   scale and the discriminator's full scale (+-75 kHz = +-0.5 FS is the emulator's guess); whether
   the real FPGA de-emphasises.
3. The scope decimation filter: the D^10 gain law is what the DSP corrects; our CIC10's droop is
   not what the DSP's edge-equaliser table (0xB863E, FUN_sw_0012c2a1) expects. Reading that table
   would give the real filter's response.
4. The scope sender's timing (1/30 s periods, burst vs stream) is the emulator's scheme; the DSP
   only needs a trigger after >= 2048 samples.
5. MCLK phase: the PLL locks MCLK to clk_sys in frequency; the AK4951 needs MCKI synchronous with
   LRCK (phase free), which holds. Measuring MCLK/BCLK/FRM on a real radio would confirm 12.288 /
   3.072 MHz / 48 kHz in minutes.
6. The routing modes of 4.3 are our reading of `FUN_20119520`; the DSP's own 0x02 words decode to
   mode 2 and so do not disturb the routing, but a real FPGA may separate the two by another
   select line.
7. Meaning of AMS, NASBS, HF_FILS; whether the FPGA also produces the "RSSI/STAT/DONE" and reads
   "CFG/FPRES/DFX_AGC" of the block diagram over the same links.
8. ~~MSEL = 100~~: confirmed 2026-12-07, passive serial with fast POR (HB Table 44).
9. What Icom's bitstream sends on DCCLK1_P/N and DCCLK2_P/N (frequency, duty, phase, dependence
   on band and power save): to be measured with an oscilloscope on the radio running Icom's
   firmware (DATASHEET_CHECK 7.5). The M2 discovery bitstream cannot show it.

Resolved since the first version: the IF-DSP boot (CPU-driven, 4.3; the BOOT_CFG straps are
000 = SPI slave), the link framing (4.2), MCLK (4.1).

## 9. Synthesis results of our design (Quartus Prime Lite 25.1std, 2026-11-22)

After the review fix (section 4): 10CL025ZU256I8G, 16 057 LEs (65 %), 13 114 registers, 68 / 132
9-bit multiplier elements, 32 / 66 M9K, 1 PLL (MCLK), 61 pins. Timing met in all corners: clk64
Fmax 74.54 MHz at slow 1.0 V 100 C (80.08 MHz at -40 C) against 64.512 MHz, worst setup slack
2.09 ns; ADC DDR capture 5.5 ns setup slack under the centre-aligned assumption of section 2.
Compressed .rbf: 338 521 bytes, inside the 512 KiB the CPU streams (stock: 348 812 bytes).
First version for comparison: 9 801 LEs, 18 M9K, no PLL, Fmax 86.97 MHz. Details:
`fpga/README.md`.

2026-12-07: after the .qsf states the passive serial scheme (no RTL change) the fit is 16 062 LEs,
Fmax 72.78 MHz (slow 100 C), .rbf 336 672 bytes; current numbers and the configuration-pin check
are in `fpga/STATUS.md`.
