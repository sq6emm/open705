# IC521 FPGA: audit of our files against the service manual drawing

Date 2026-12-07. Read-only audit. Audited: `SPEC.md` (section 1), `M2_DISCOVERY.md`, `STATUS.md`,
`quartus/ic705_disc.qsf` ("disc"), `quartus/ic705_fpga.qsf` ("full"). Nothing in the designs was
changed. Source: the IC-705 service manual PDF (a local copy, not published), read as images with
`tools/smview.sh crop <page> <x> <y> <w> <h> [dpi]` (regions in points, page 1190 x 842).

How to re-check a row: run the crop given in the "Crop" column / group header and open the PNG in
`out/sm/`. Notation `p83 735 150 230 135` = page 83, x 735, y 150, width 230, height 135.

Reading rules used (each checked on the crops):
- p.83 FPGA blocks: the ball number is printed just above its wire, the pin function to the right.
- p.81 SHARC and p.84 DV-DSP: ball number above (or left of) its wire, pin name centred on the wire.
- p.85 CPU: port name level with / slightly below its wire. Calibration repeated: FRM = C21 = P2_9,
  BCLK = D20 = P2_8, DSPCK/DSPCS/DSPR = P3_0/P3_1/P3_2, RBT_CFG = P2_2, RBT_ST = P2_3, RBT_BT = P2_7,
  RBT_CK/CS/DO/DI = P4_0..P4_3 (crops `p85 480 205 160 130 500`, `p85 480 330 160 130 500`).
- Off-sheet ports: the arrow head shows the direction relative to the sheet; a diamond is
  bidirectional.

Sheets (PDF pages, verified by their titles): 77 block diagram, 80 MAIN 1/8 (DC-DC), 81 MAIN 2/8
(IF-DSP), 82 MAIN 3/8 (ADC/DAC), 83 MAIN 4/8 (FPGA), 84 MAIN 5/8 (DV-DSP), 85 MAIN 6/8 (CPU),
86 MAIN 7/8 (sub CPU / ALC), 61 / 63 / 65 MAIN UNIT board layout, bottom view (B-8984G / H / I).

Confidence words: "drawn" = seen on the crop. "recalled" = from memory of a data sheet, not in the
manual, to be checked. "layout" = read from the copper artwork on p.61 (lower confidence than the
schematic, but independent of it).

## 0. Verdict for M3 (first load of the listen-only bitstream)

**The schematic shows nothing that makes the M2 bitstream electrically unsafe.** Its only driven
ball, A3 = FRM, is drawn as an FPGA-sourced net on all four sheets that carry it, and every other
pin on that net is high-impedance in the M3 state (section 3). All 35 named balls and all 13
configuration / JTAG balls are assigned as the drawing shows.

**Two changes are needed before M3, plus document corrections:**

1. **Ball N1 is a 27th "hidden" ball and is missing from every file.** p.83 draws N1
   (DIFFIO_L13n, bank 2, 1.8 V) with a stub and no cross, exactly like J2 / J1 / P2 / P1; the board
   layout shows it routed through R523. In M2 it is "unused, input tri-stated", so it is safe, but
   it is not observed. Add it (channel 60 is free) so the discovery covers every routed ball. This
   changes the .rbf and its CRC.
2. **The weak pull-ups on the four DCCLK balls and on NASBS work against board pull-downs that our
   documents say do not exist.** DCCLK1_N: R2 100k; DCCLK1_P: R7 100k; DCCLK2_P: R45 100k and R203
   100k; DCCLK2_N: R504 100k and R507 100k; NASBS: R1086 100k, all to ground. With the FPGA's
   pull-up these nets sit at a divider level (roughly 1.8 .. 3.1 V over the pull-up's tolerance,
   recalled 7 .. 41 k), not at a logic level. This is the same state as during every stock
   configuration, so it is not a hazard; but M2_DISCOVERY 2.3 is built on the opposite assumption
   ("floating", "cannot fight anything"), and the M3 expectation "should read high" and the abort
   rule "a DCCLK channel reading low" are not reliable. Decide: either plain inputs without pull-up
   on these five balls (the board then holds a solid low, the state it was designed to have with
   no FPGA: regulators in their default mode, Q1051 off), or keep the pull-ups and rewrite 2.3,
   step 5 and the abort rule. My recommendation is the first.
3. Corrections listed in section 5 (no effect on the bitstream).

For the full design (not M3): the DAC bit order of the upper four bits is probably wrong, and
DCCLK2_P / DCCLK2_N feed other regulators than SPEC says (sections 2.4, 4.5).

## 1. Every ball of IC521 as drawn on p.83

All 256 balls of the package are drawn on p.83 (checked by listing every ball label of the page:
256 distinct, none missing, none twice). There are 11 symbol blocks: IOBANK_1 .. IOBANK_8, VCC,
POWER/IO, GND. The drawn ball types and banks agree with Quartus' own pin file
(`out/fpga/reports/ic705_disc.pin`) for all 256 balls.

Totals as drawn: 35 named signal balls, 13 configuration / JTAG / MSEL balls, 27 balls with a stub
and no net name, 87 balls with a cross (not connected), 94 supply and ground balls.

Columns "SPEC", "disc", "full": what our files say for the ball. "=" means same ball, same net, IO
standard of the bank as drawn.

### 1.1 Bank 1, VCCIO1 = E3, G3 on 3R3V (crop `p83 735 150 230 135`)

| Ball | Function as printed | Net | Series R | Goes to (as drawn) | SPEC | disc | full | Result |
|---|---|---|---|---|---|---|---|---|
| C2 | DIFFIO_L3p | DFR_WFM | R533 22 | 2/8: IC202 M11 DAI_P06 (no R there). Port: out | = | = (in, pull-up) | = | MATCH |
| D1 | DIFFIO_L4n | DFR_RXIF | R534 22 | IC202 N6 DAI_P01. Out | = | = | = | MATCH |
| G2 | DIFFIO_L6p | DFR_SCIF | R535 22 | IC202 M8 DAI_P07. Out | = | = | = | MATCH |
| G1 | DIFFIO_L6n | DFX_TXIF | none | IC202 L1 DAI_P03 through R237 22. In | = | = | = | MATCH |
| H2 | DATA0 | RBT_DI | none | CPU N22 P4_3; R584 100k to 3R3V; FPGA A11; IC553 SO not drawn connected (4.4) | = | config input | regular I/O (STATUS: to be fixed) | MATCH |
| H1 | DCLK | RBT_CK | none | CPU P20 P4_0; R585 100k to 3R3V; FPGA A10 (R529); IC553 pin 6 SCK | = | config input | Quartus default drives ground (STATUS: to be fixed) | MATCH (SPEC) |
| F4 | nSTATUS | RBT_ST | none | R581 10k to 3R3V; CPU G20 P2_3. Out | = | = | = | MATCH |
| H5 | nCONFIG | RBT_CFG | none | R582 100k to ground; CPU F21 P2_2. In | = | = | = | MATCH |
| J3 | nCE | ground | | | = | | | MATCH |
| H4 | TDI | FPTDI | R552 22 | IC552 pin 6 (1Y) | = | | | MATCH |
| H3 | TCK | FPTCK | R551 22 | IC551 pin 6 (1Y) | = | | | MATCH |
| J5 | TMS | FPTMS | R553 22 | IC552 pin 4 (2Y) | = | | | MATCH |
| J4 | TDO | FPTDO | none | IC551 pin 3 (2A) | = | | | MATCH |

Crossed: C1 (DIFFIO_L3n/DATA1/ASDO), D2 (DIFFIO_L4p/FLASH_nCE/Ncso), E2 (DIFFCLK_0p), E1
(DIFFCLK_0n), F3 (VREFB1N0), **B1 (IO)**. SPEC lists "F1 ... IO": **MISMATCH**, the crossed IO
ball is B1; F1 is a ground ball (GND block, and Quartus' pin file).

### 1.2 Bank 2, VCCIO2 = K3, M3 on 1R8V (crops `p83 590 180 150 120 450`, zoom `p83 605 200 60 85 900`)

| Ball | Function | Drawn | SPEC | disc | full | Result |
|---|---|---|---|---|---|---|
| J2 | DIFFIO_L7p | stub, no name, no cross | hidden | HB_J2, 1.8 V | ADC_SCLK (guess) | MATCH (as stub) |
| J1 | DIFFIO_L7n | stub | hidden | HB_J1 | ADC_SDIO (guess) | MATCH (as stub) |
| **N1** | **DIFFIO_L13n** | **stub, no name, no cross** | listed nowhere | not assigned (reserved input, tri-stated) | not assigned (reserved input with weak pull-up) | **NOT IN OUR FILES** |
| P2 | DIFFIO_L15p | stub | hidden | HB_P2 | ADC_CSB (guess) | MATCH (as stub) |
| P1 | DIFFIO_L15n | stub | hidden | HB_P1 | ADC_OR (guess) | MATCH (as stub) |

Crossed: K2, K1, L2, L1, N2, M2 (DIFFCLK_1p), M1 (DIFFCLK_1n), L3 (VREFB2N0), K5 (RUP1), L4
(RDN1), R1 (IO). N2, directly above N1, has a cross; N1 has none.

### 1.3 Bank 3, VCCIO3 = P4, P7, T1 on 1R8V (crop `p83 590 300 150 160 450`)

| Ball | Function | Drawn | SPEC / disc / full | Result |
|---|---|---|---|---|
| R3, T3 | DIFFIO_B2p / B2n | stub | hidden / HB_* 1.8 V / ADC_D[0], [1] (guess) | MATCH (as stub) |
| R5, T5 | DIFFIO_B6p / B6n | stub | hidden / HB_* / ADC_D[2], [3] | MATCH (as stub) |
| R6, T6 | DIFFIO_B7p / B7n | stub | hidden / HB_* / ADC_D[4], [5] | MATCH (as stub) |
| R7, T7 | DIFFIO_B8p / B8n | stub | hidden / HB_* / ADC_D[6], [7] | MATCH (as stub) |
| T8 | DIFFCLK_6n | stub | hidden / HB_T8 / ADC_DCO (guess) | MATCH (as stub) |

Crossed (16): N3, P3, N5, N6, M7, L8, M8, N8, P8, R8 (DIFFCLK_6p), R4, T4, P6, T2, M6, L7. Same
list as SPEC.

### 1.4 Bank 4, VCCIO4 = P10, P13, T16 on 3R3V (crop `p83 365 185 160 135 450`)

| Ball | Function | Drawn | SPEC / disc / full | Result |
|---|---|---|---|---|
| R11, T11 | DIFFIO_B17p / n | stub | hidden / HB_* 3.3-V LVCMOS / DAC_D[0], [1] (guess) | MATCH (as stub) |
| R12, T12 | DIFFIO_B18p / n | stub | DAC_D[2], [3] | MATCH (as stub) |
| R13, T13 | DIFFIO_B20p / n | stub | DAC_D[4], [5] | MATCH (as stub) |
| T14, T15 | DIFFIO_B23p / n | stub | DAC_D[6], [7] | MATCH (as stub) |
| T9 | DIFFCLK_7n | stub | hidden / HB_T9 / CLK64 (guess) | MATCH (as stub) |

Crossed (11): N9, R10, T10, N12, R9 (DIFFCLK_7p), P14, R14, P11 (VREFB4N0), M10, N11, P9. Same
list as SPEC.

### 1.5 Bank 5, VCCIO5 = K14, M14 on 3R3V (crop `p83 340 330 180 125 450`)

| Ball | Function | Net | Goes to | SPEC / disc / full | Result |
|---|---|---|---|---|---|
| K15 | DIFFIO_R10p | FP_STB | 7/8: IC901 C6 PA10 through R905 22. In | = | MATCH |
| K16 | DIFFIO_R10n | FP_CLK | IC901 D7 PA8 through R907 22. In | = | MATCH |
| L16 | DIFFIO_R11n | FP_TXD | IC901 C7 PA9 through R906 22; R924 100k on p.86. In | = | MATCH |
| N15, N16 | DIFFIO_R13p / n | stub | | hidden / HB_* / DAC_D[8], [9] (guess) | MATCH (as stub) |
| R16, P16 | DIFFIO_R15p / n | stub | | hidden / HB_* / DAC_D[10], [11] (guess) | MATCH (as stub) |

Crossed (11): J13, J14, J15, J16, L15, L13, M15, M16, L14, N14, P15. Same as SPEC. Sub-CPU pins:
crops `p86 270 330 110 100 600`, `p86 250 400 130 60 500`, port `p86 90 650 200 70 400`.

### 1.6 Bank 6, VCCIO6 = E14, G14 on 3R3V (crop `p83 515 640 220 125`)

| Ball | Function | Net | Goes to | SPEC / disc / full | Result |
|---|---|---|---|---|---|
| C15 | DIFFIO_R1p | AMS | 7/8: Q1056 (LDTA114EE) -> Q1055, and the gate of Q1054 (RUM002N02). Out. *(Added 2026-12-07: AMS is on Q1056's emitter, base lead on ground: `p86 890 530 150 90 1200`, DATASHEET_CHECK 3.1)* | = | MATCH |
| C16 | DIFFIO_R1n | HF_FILS | port "To MAIN UNIT 3/8 (ADC/DAC)", out. Not drawn anywhere on p.82 | = | MATCH |
| G16 | DIFFIO_R5n/INIT_DONE | NASBS | 7/8: gate of Q1051 (RUM002N02), R1086 100k to ground. Out | = | MATCH |
| H14 | CONF_DONE | RBT_BT | R587 10k and R545 100k to 3R3V; gate of Q521; CPU C22 P2_7. Out | = | MATCH |
| H13 | MSEL0 | ground | | = | MATCH |
| H12 | MSEL1 | ground | | = | MATCH |
| G12 | MSEL2 | 1R8V | | = | MATCH |

Crossed (10): F15 (CLKUSR), F16 (nCEO), G15 (CRC_ERROR), E15, E16 (DIFFCLK_2p/n), F14
(VREFB6N0), F13, B16, D16, D15. SPEC says "E15..D15 (11 balls)": there are 10.

### 1.7 Bank 7, VCCIO7 = A16, C10, C13 on 3R3V (crop `p83 515 490 220 160`)

| Ball | Function | Net | Series R | Goes to | SPEC / disc / full | Result |
|---|---|---|---|---|---|---|
| D9 | DIFFIO_T15p | RBT_DO_IF | R526 22 | IC202 J1 DPI_P01 through R233 22, C233 100p; also port to 3/8 (p.81). Bidirectional | = | MATCH |
| C9 | DIFFIO_T15n | RBT_DI_IF | R527 22 | IC202 K1 DPI_P02 through R236 22. p.83 port: out; p.81 port: out of the DSP sheet (the sheets disagree) | = (SPEC: out) | MATCH, direction not settled |
| B10 | DIFFIO_T16p | RBT_CS | R528 22 | CPU P22 P4_1; R586 100k to 3R3V. Bidirectional | = | MATCH |
| A10 | DIFFIO_T16n | RBT_CK | R529 22 | CPU P4_0, IC553 pin 6, DCLK, R585. Bidirectional | = | MATCH |
| B11 | DIFFIO_T20p | RBT_DO | R530 22 | IC553 pin 5 SI, CPU P21 P4_2, R583 100k. Bidirectional | = | MATCH |
| A11 | DIFFIO_T20n | RBT_DI | none | CPU P4_3, DATA0, R584. Port: out | = | MATCH |
| B12 | DIFFIO_T21p | RBT_CS_DV | none | 5/8: IC602 P4 (SPI_CS0) through R623 10; R656 100k pull-up (R655..R657 go to a rail above the port; the rail name was not followed). In | = | MATCH |
| A12 | DIFFIO_T21n | RBT_CK_DV | none | IC602 N3 (SPI_CLK) through R627 10; R654 100k to ground. In | = | MATCH |
| B13 | DIFFIO_T22p | RBT_DO_DV | none | IC602 N6 (SPI_TX) through R626 10; R655 100k pull-up. In | = | MATCH |
| A13 | DIFFIO_T22n | RBT_DI_DV | R531 22 | IC602 P6 (SPI_RX) through R622 10; R657 100k pull-up. Out | = | MATCH |
| D14 | DIFFIO_T24p | HSK0 | none | p.83: from 6/8 (CPU K3 P7_6). p.81: IC202 A13 (DATA2) through R217 22, R331 220k to 3R3V. In | = | MATCH |
| C14 | DIFFIO_T24n | SCS_ADC | none | IC202 A10 (DATA7), no resistor. In | = | MATCH |

Crossed (12): E9, F9, A15, D12, D11, B9, A9 (DIFFCLK_5p/n), B14, A14, C11 (VREFB7N0), E11, E10.
DV-DSP crops: `p84 420 130 300 190`, `p84 428 290 150 85 800`, `p84 800 570 230 110 350`.

### 1.8 Bank 8, VCCIO8 = A1, C4, C7 on 3R3V (crop `p83 735 465 230 150`)

| Ball | Function as printed | Net | Series R | Goes to | SPEC / disc / full | Result |
|---|---|---|---|---|---|---|
| A3 | DIFFIO_T2p | FRM | R536 22 | section 3 | = (disc: the one output) | MATCH |
| A2 | DIFFIO_T2n | MCLK | R537 22 | IC202 F1 CLKIN (direct); IC251 / IC301 pin 15 MCKI (R260, R310 22); IC602 A8 CLKIN. Out | = | MATCH |
| B3 | IO | BCLK | R544 22 | IC202 L14 DAI_P04 (R246 22); IC251 / IC301 pin 14 BICK (R259, R309); IC602 L11 + L10 (R673 22); CPU D20 P2_8 (R703 22). Out | = | MATCH |
| B4 | DIFFIO_T3p | RBT_CK_IF | R538 22 | IC202 J2 DPI_P03 through R234 22, C234 100p; also port to 3/8. Bidirectional | = | MATCH |
| A4 | DIFFIO_T3n | DSPCS | none | CPU AA7 **P3_1** (R705 22); IC202 L4 DPI_P06, R239 100k to 3R3V. In | ball =; SPEC text "P3_0" | MATCH ball, **MISMATCH CPU port in SPEC** |
| B5 | DIFFIO_T5p | DSPR | none | CPU Y7 P3_2 (R706 22); IC202 L3 DPI_P08. In | = | MATCH |
| A5 | DIFFIO_T5n/DATA7 | DSPCK | none | CPU AB6 P3_0 (R704 22); IC202 K3 DPI_P05. In | = | MATCH |
| B6 | DIFFIO_T7p | DCCLK1_P | R539 22 | 1/8: IC2 ADP2370ACPZ pin 4 SYNC through R5 0, R7 100k to ground. Out | = | MATCH |
| A6 | DIFFIO_T7n | DCCLK1_N | R540 22 | 1/8: IC1 TPS62110RSAR pin 5 SYNC through R1 0, R2 100k to ground. Out | = | MATCH |
| B7 | **DIFFIO_T9p/DATA4** | RBT_CS_IF | R541 22 | IC202 K2 DPI_P04 and IC202 B1 (ADDR0). Bidirectional | ball =; SPEC prints "DIFFIO_T7n" | MATCH ball, **MISMATCH function name in SPEC** |
| A7 | DIFFIO_T9n | PSVS | none | CPU J3 P7_3 (R734 22); IC202 B14 (DATA0) and M2 (DPI_P12). In | = | MATCH |
| F8 | DIFFIO_T10p/DATA3 | DCCLK2_P | R542 22 | 1/8: **IC41** TPS62300DRC pin 8 MODE/SYNC, R45 100k to ground; 2/8: **IC201** TPS62300DRC (1R2V) pin 8, R203 100k to ground. Out | ball =; SPEC: "IC501" | MATCH ball, **MISMATCH destination** |
| E8 | DIFFIO_T10n/DATA2 | DCCLK2_N | R543 22 | this sheet only: **IC501 and IC502** pin 8 MODE/SYNC, R504 and R507 100k to ground | ball =; SPEC: "IC502" only | MATCH ball, **MISMATCH destination** |

Crossed (10): D6, E6 (DATA6), C8, B8, A8 (DIFFCLK_4p/n), D3, C3, C6 (VREFB8N0), E7 (DATA5), D8.
Same list as SPEC.

### 1.9 Supply and ground balls (crops `p83 290 465 200 240 330`, `p83 990 640 110 125`)

- VCCINT (18) on FPGA1R0V: G6, G7, K7, H11, H6, G10, G9, G8, J6, L6, K9, K10, M9, M11, K11, J12,
  F11, F7.
- VCCD_PLL1..4 (N4, D13, D4, N13) on FPGA1R0V behind a second bead, EP504.
- VCCA1..4 (L5, F12, F5, L12) on FPGA2R5V.
- GND (44) and GNDA1..4 (M5, E12, E5, M12): F6, F10, G11, K12, J11, L11, L10, L9, K8, K6, H7, H8,
  H9, H10, J7, J8, J9, J10, B2, B15, C5, C12, D7, D10, E4, E13, G5, F2, F1, D5, H15, H16, R15, R2,
  P12, P5, N10, N7, M13, M4, K13, K4, G13, G4.

### 1.10 Summary of section 1

| | Count |
|---|---|
| Balls drawn | 256 of 256 |
| Balls with a connection (named 35, config 13, stubs 27) | 75 |
| Ball / net / bank agree with SPEC and both .qsf | 74 |
| Not in our files | 1 (N1) |
| In our files but not in the schematic | 0 |
| IO standard per bank in both .qsf against the drawn VCCIO rail | all agree (1.8 V on banks 2 / 3, 3.3 V elsewhere) |
| Wrong attributes in SPEC text | 6 (section 5.1) |

## 2. The hidden balls, the ADC, the DAC and the clock

### 2.1 What p.83 shows

27 balls end in a short stub with no net name and no cross: bank 2: J2, J1, **N1**, P2, P1 (5);
bank 3: R3, T3, R5, T5, R6, T6, R7, T7, T8 (9); bank 4: R11, T11, R12, T12, R13, T13, T14, T15,
T9 (9); bank 5: N15, N16, R16, P16 (4). No ball is missing from the page: every block is complete,
so no bank "hides" balls; the balls are drawn, only their nets are not.

The same drawing style (stub, no name, no cross) is used on p.83 for three more pins: IC553 pin 1
(CE#) and pin 2 (SO), and IC551 pin 4 (2Y, the buffered TDO). So a stub means "connected, net not
printed", not "unused".

### 2.2 What p.82 and p.77 show (crops `p82 0 0 1190 842 110`, `p82 500 315 320 200 330`, `p77 330 150 240 260 300`)

- p.82 has two empty dashed boxes, "TX DAC BLOCK" and "RX ADC BLOCK". No converter, no part number,
  no FPGA-side net inside them. The words AD9266, AD9706, LTC do not occur anywhere in the manual's
  text (pages 1..104 searched). **The ADC and DAC part numbers are not in the manual.**
- Reference oscillator, drawn: X411, Icom part CR-1089 (frequency printed only on p.77: "TCXO
  64.512MHz"), VCC from REF3R3V (IC411 LP5907MFX), VCONT from port REFV_ (6/8) through R411 18k,
  R413 47k to ground, R412 100k to the supply (crop `p82 240 420 280 100 330`).
- Clock chain, drawn: X411 OUT -> C417 -> Q411 (BFR193F) / Q412 (2SAR502UB) -> R425 47 -> C426 ->
  IC414 SN74LVC1GU04 (R426 10k feedback). From IC414's output:
  - R427 47 -> IC416 SN65LVDS1DBV pin 5 D; outputs Y (pin 4) and Z (pin 3) enter the RX ADC BLOCK
    (the ADC's differential sample clock);
  - R418 47 -> IC412 SN74LVC1G04 -> **R420 100 -> into the TX DAC BLOCK**;
  - R421 47 -> IC413 SN74LVC1G04 -> **R423 100 -> into the TX DAC BLOCK**, and R424 100 -> IC415
    SN74LVC1G04 -> R428 / C429 / L411 filter -> R430, R432 -> J411 (reference output).
  All four gates are supplied from REF3R3V through EP413: the clock that reaches the FPGA is a
  3.3 V CMOS signal (M2_DISCOVERY 6 tags this [A]; the drawing confirms it up to the block edge).
- p.77 block diagram: IC413 -> "DACCLK"; **IC412 -> IC521 FPGA** (one line); IC416 -> RX ADC BLOCK
  (two lines). Between the RX ADC BLOCK and the FPGA: **one bus ADC -> FPGA, one bus FPGA -> ADC,
  two single lines FPGA -> ADC**. One bus FPGA -> TX DAC BLOCK. No ball numbers.
- Nets that enter the hidden blocks by name: HF_FILS (p.83, from C16); from 2/8 (p.81 port "To MAIN
  UNIT 3/8"): DACTLS, RXATTS, TXFS, RXTHRUS, SCS_ATT, SCS_DAC, **RBT_DO_IF, RBT_CK_IF** (the SHARC's
  SPI data and clock also go to the DAC / attenuator side); SCS_ADC goes to the FPGA only (C14).
  That fits "the FPGA passes the DSP's SPI on to the 1.8 V ADC".

**Per FPGA-side net: can a ball number be read from the schematic? No, for every one of them**
(ADC data, DCO, over-range, ADC SPI, DAC data, FPGA clock, HF_FILS inside the block, SCEN's source).

### 2.3 What the board layout adds (p.61, "MAIN UNIT (B-8984G: Bottom view)")

SPEC 0 says the board views only say "under the shield case". That is true of pp.8-10, but the
layout drawings p.61 / 63 / 65 show the copper of the FPGA side, with reference designators
(crops `p61 640 440 150 150 700`, `p61 704 461 36 44 2200`, `p61 704 503 36 44 2200`,
`p61 694 461 40 26 2400`, `p61 676 524 50 40 2000`; the errors poppler prints for this page are
font warnings).

Orientation of IC521 on the crop (2:1 drawing, ball pitch 4.53 pt): rows A -> T run left to
right, columns 16 -> 1 run top to bottom. Checked four ways: the balls with a trace on the right
edge are exactly the schematic's stub balls and T4 / R4 / T10 / R10 have none; T16 (VCCIO4) goes
to a via; L16 (FP_TXD) has a trace while M16, M15, L15 (crossed) have none; R533 / R534 / R535
sit on the column-1 side.

Read from the copper (layout, not schematic):

| Parts | FPGA balls, in the order of the array elements | Other end |
|---|---|---|
| R493 (4-resistor array) | N16, N15, P16, R16 | IC401, 32-pin QFN |
| R492 | T15, T14, T13, R13 | IC401 |
| R491 | T12, R12, T11, R11 | IC401 |
| R479 | T7, R7, T6, R6 | IC471, 32-pin QFN |
| R478 | T5, R5, T3, R3 | IC471 |
| R521, R522, R523, R524, R525 | J2, J1, **N1**, P2, P1 | not followed |
| (wide trace, no resistor at the ball) | T9 | leaves towards the clock parts; end not followed |
| (via beside the ball) | T8 | continues on another layer; R477 (single resistor) at IC471 is the likely other end, not proven |

Consequences:
- **IC401 = the DAC (12 lines) and IC471 = the ADC (8 lines)**: reference designators that are not
  in our files. Both are 32-pin QFN, as the AD9706 and AD9266 are. The split "12 balls of banks
  4 / 5 = DAC data, 8 balls of bank 3 = ADC data" is confirmed by the copper.
- T9 does not go through a resistor array and has the widest trace: consistent with the clock
  input. T8 is the only bank-3 ball that leaves through a via: consistent with DCO.
- **N1 is routed** (R523), like the other four bank-2 balls. R521..R525 are not on any schematic
  sheet.
- ADC order: along the arrays the balls run T7, R7, T6, R6, T5, R5, T3, R3. The full design's
  guess (R3, T3, R5, T5, R6, T6, R7, T7 = D1_D0 .. D15_D14) is this sequence read backwards, so it
  is either right or exactly reversed.
- **DAC order: along the arrays the balls run R11, T11, R12, T12, R13, T13, T14, T15, R16, P16,
  N15, N16.** The full design assumes ... T15, **N15, N16, R16, P16** for D8..D11. If the DAC's
  data pins are in bit order along the package (recalled for the AD970x family, to be checked in
  the data sheet together with the pin-1 mark of IC401), D8..D11 are R16, P16, N15, N16, or the
  whole word is reversed. Either way the present guess for the upper four bits is probably wrong.
  M2 cannot measure DAC balls (nothing drives them), so this layout reading is the only evidence.

## 3. Nets the M2 bitstream drives or relies on

### 3.1 FRM (the only driven net)

Everything on the net, as drawn:

| Part | Pin | Series R | Sheet / crop | Can it drive the net? |
|---|---|---|---|---|
| IC521 FPGA | A3 | R536 22 | `p83 735 465 230 150` | the source: port arrows point out of 4/8 to 2/8, 5/8 and 6/8 (`p83 960 150 200 160`, `p83 960 305 200 200`) |
| IC202 ADSP-21478 | N14 DAI_P14 | R244 22 | `p81 500 360 160 270` | a routable DAI pin, so only if the DSP firmware makes it an output. In reset: high-impedance (recalled) |
| IC251 AK4951EN | pin 13 LRCK | R258 22 | `p81 590 235 180 90 500` | only in master mode, set over I2C (SCL / SDAT from IC202 only). Default after power-down: slave, input (recalled) |
| IC301 AK4951EN | pin 13 LRCK | R308 22 | `p81 590 520 180 80 500` | same |
| IC602 TMS320C5517 | M11 McBSP_FSX and L12 McBSP_FSR, tied together | R672 22 | `p84 420 130 300 190`, `p84 575 290 120 85 800` | FSX can be an output if the DV-DSP firmware sets it. In reset: input (recalled) |
| CPU RZ/A1H | C21 P2_9 | R735 22 | `p85 480 205 160 130 500` | only if the CPU makes P2_9 an output (SSIWS0 master or port output) |

- No pull-up or pull-down resistor is drawn on FRM on any sheet.
- Port arrows: p.83 out; p.81 "To MAIN UNIT 4/8" FRM in (`p81 1040 670 100 80 700`); p.84 "To MAIN
  UNIT 4/8" FRM in (`p84 85 225 260 90`); p.85 "To MAIN UNIT 4/8" FRM in (`p85 400 600 290 170 330`).
  All four sheets agree: FRM, BCLK and MCLK come from the FPGA sheet.
- The "22R marks the driver end" rule of SPEC does not hold for this net: every end has a 22 ohm
  resistor. It is the arrows that show the source.
- Two different drivers would meet through at least 44 ohm (two series resistors).

**Conclusion: "the FPGA is the only driver of FRM" is true by the schematic for the stock signal
flow, and true in the M3 state on three conditions that are already in M2_DISCOVERY 2.6:** DRESD
held low by the CPU (note R325, 47k pull-up on DRESD on p.81: a floating P7_5 releases the SHARC,
crop `p81 930 465 220 90 450`), DRESDD held low, and P2_9 kept a port input. The schematic cannot
show what firmware does with DAI_P14 or FSX; that part of the claim rests on the firmware analysis,
not on the drawing.

Two inaccuracies in M2_DISCOVERY that do not change the conclusion: the loads are not "three other
inputs" but six pins on five parts; and the two codecs are not "held in reset" by anything the CPU
controls (their PDN pins come from IC202 C2 and D2 through R253 / R301 1k, with no pull resistor
drawn). They cannot drive FRM anyway unless IC202 programs them as masters.

### 3.2 DSPCK, DSPCS, DSPR (inputs of the read-out)

| Net | FPGA | CPU | IC202 | Pulls | Other drivers |
|---|---|---|---|---|---|
| DSPCK | A5 | AB6 P3_0, R704 22 | K3 DPI_P05 | none drawn | none: IC202's pin is the SPI clock input of a slave port; high-impedance in reset |
| DSPCS | A4 | AA7 P3_1, R705 22 | L4 DPI_P06 | R239 100k to 3R3V | none |
| DSPR | B5 | Y7 P3_2, R706 22 | L3 DPI_P08 | none drawn | none |

Port arrows: out of 6/8 (p.85) into 2/8 (p.81) and 4/8 (p.83), consistent on all three sheets.
The CPU is the only driver. DSPX (P3_3, IC202 M4 DPI_P07 through R243 22, R328 220k pull-up) is
the return line; it does not reach the FPGA sheet, so it could not be used for the read-out.
M2_DISCOVERY's table 1.2 is right; SPEC's DSPCS row has the wrong CPU port.

## 4. Configuration and power, as drawn

### 4.1 Configuration pins (crops `p83 515 640 220 125`, `p83 930 360 150 170`)

- MSEL0 (H13) and MSEL1 (H12) to ground, MSEL2 (G12) to the 1R8V rail: MSEL[2:0] = 100. Which
  scheme that selects is not on the drawing (recalled: passive serial, fast power-on reset; to be
  checked in the handbook as STATUS already says).
  *Added 2026-12-07 after the data-sheet check: confirmed, HB Table 44. MSEL2 on 1R8V is not
  the VCCA the handbook asks for; see DATASHEET_CHECK 1, row 4.*
- nCE (J3) to ground. nCEO (F16) crossed.
- nSTATUS: R581 10k to 3R3V. CONF_DONE: R587 10k to 3R3V, plus R545 100k to 3R3V at the gate of
  Q521. nCONFIG: R582 100k to ground, so the FPGA is held unconfigured while the CPU pin floats.
- LED: Q521 (RZM002P02, P-channel), gate on CONF_DONE, source on 3R3V, drain -> R532 270 -> DS521
  (SML-D12P8WT86) -> ground. **The LED is lit while CONF_DONE is low** (not configured or
  configuration failed) and off when configured.
- DATA1/ASDO (C1) and FLASH_nCE/nCSO (D2) crossed: the FPGA cannot run active serial by itself.
- RBT_DO, RBT_DI, RBT_CK, RBT_CS: R583, R584, R585, R586, 100k each to 3R3V.

### 4.2 JTAG (crops `p83 745 285 180 135`, `p83 760 310 150 100 600`)

- TCK: net label "TCK" with R554 1k to ground -> IC551 (74LVC2G17GW) pin 1 (1A) -> pin 6 (1Y) ->
  R551 22 -> FPTCK -> H3.
- TDI: R556 100k to 3R3V -> IC552 pin 1 (1A) -> pin 6 -> R552 22 -> FPTDI -> H4.
- TMS: R555 100k to 3R3V -> IC552 pin 3 (2A) -> pin 4 -> R553 22 -> FPTMS -> J5.
- TDO: J4 -> FPTDO -> IC551 pin 3 (2A) -> pin 4 (2Y): a stub with no net.
- **No connector, no check point and no pad is drawn for any of the four.** The label "TCK" occurs
  nowhere else for the FPGA (the TCK / TDI / TMS / TDO words on p.84 are the DV-DSP's own JTAG).
  The buffer inputs must end on pads that the schematic does not show. As a recovery or debug path
  JTAG is therefore not located; finding the pads needs the board layout or the board itself.
  SPEC's "to the JTAG pads" is not confirmable.

### 4.3 Supplies (crops `p83 60 100 320 130`, `p83 100 460 300 210`, `p83 330 95 300 260 220`)

| Rail | Source as drawn | Feeds |
|---|---|---|
| 3R3V (test point FPGA3R3V) | from 1/8 through EP501 | VCCIO1, 4, 5, 6, 7, 8; IC553; pull-ups; IC551 / IC552; IC503 input |
| 1R8V (test point FPGA1R8V) | IC501 TPS62300DRC: VIN / AVIN from H5R3V through L501, EN = PWRS, ADJ / FB with R501 + R503 (330k + 330k) and R502 330k, SW -> L502 2.2 uH -> L505 -> rail; behind EP502 for the FPGA. The rail also leaves the sheet to 2/8 and 5/8 | VCCIO2, VCCIO3, MSEL2 |
| FPGA1R0V | IC502 TPS62300DRC: VIN from the same H5R3V riser through L503, EN = PWRS, R505 220k / R506 330k, L504 2.2 uH, EP503 | VCCINT; through EP504 the four VCCD_PLL balls |
| FPGA2R5V | IC503 TLV70025DCKR from 3R3V, EN tied to IN | VCCA1..4 |

The riser that feeds L501 and L503 starts at the H5R3V port; its two flags on the drawing read
"1R8V" (a drafting slip; the flag at IC501's VIN reads "H5R3V").

### 4.4 Flash IC553, IS25LP016D (crops `p83 780 630 180 125`, `p83 890 700 40 35 1200`)

| Pin | Name | Drawn |
|---|---|---|
| 1 | CE# | **short stub, no net name, no cross** |
| 2 | SO (IO1) | **short stub, no net name, no cross** |
| 3 | WP# (IO2) | 3R3V |
| 4 | GND | ground |
| 5 | SI (IO0) | RBT_DO |
| 6 | SCK | RBT_CK |
| 7 | HOLD# (IO3) | 3R3V |
| 8 | VCC | 3R3V, C570 0.1 |
| 9 | pad | ground |

At 1200 dpi there is nothing more to read at pins 1 and 2. RBT_CS and RBT_DI are the two boot nets
with no flash pin drawn, so "CE# = RBT_CS, SO = RBT_DI" is the obvious reading, but it is an
inference: SPEC tags it [C], the drawing does not confirm it.

### 4.5 DC-DC sync clocks

| Net | Ball | Regulator, pin name on the drawing | Pull | Crop |
|---|---|---|---|---|
| DCCLK1_P | B6 | IC2 ADP2370ACPZ, pin 4 "SYNC" (R5 0 in series; the net continues down the sheet, not followed; *followed 2026-12-07: to pin 4 SYNC of IC3 ADP2370ACPZ, `p80 40 130 350 380 300`*) | R7 100k to ground | `p80 50 140 330 150` |
| DCCLK1_N | A6 | IC1 TPS62110RSAR, pin 5 "SYNC" (R1 0 in series) | R2 100k to ground | same |
| DCCLK2_P | F8 | IC41 TPS62300DRC, pin 8 "MODE/SYNC" (p.80) | R45 100k to ground | `p80 780 150 330 130` |
| DCCLK2_P | F8 | IC201 TPS62300DRC (1R2V for the IF-DSP), pin 8 "MODE/SYNC" (p.81) | R203 100k to ground | `p81 50 110 400 110 330` |
| DCCLK2_N | E8 | IC501 TPS62300DRC (1R8V), pin 8 "MODE/SYNC" | R504 100k to ground | `p83 60 100 320 130` |
| DCCLK2_N | E8 | IC502 TPS62300DRC (FPGA1R0V), pin 8 "MODE/SYNC" | R507 100k to ground | `p83 100 460 300 210` |

Every sync input has its own 100k pull-down: with no FPGA the regulators see a solid low. DCCLK2_N
does not leave p.83 (it is not in the "To MAIN UNIT 1/8" port, which carries DCCLK1_P, DCCLK1_N,
DCCLK2_P).

### 4.6 Directions of the remaining off-sheet nets (p.83 ports; crops `p83 960 150 200 160`, `p83 960 305 200 200`, `p83 960 500 200 120`)

| Net | p.83 arrow | Other sheet |
|---|---|---|
| PSVS | in, from 6/8 | p.85: out of the CPU (P7_3), also to 2/8 |
| SCEN | **out, to 6/8**; no FPGA ball carries the name | p.85: in to the CPU, B16 P1_7, **R826 47k pull-up to 3R3V** (`p85 40 600 450 180 200`) |
| HSK0 | in, from 6/8 | p.85: out of the CPU (K3 P7_6) to 2/8; p.81 draws it as leaving 2/8 to both 6/8 and 4/8. Two sheets against one: the CPU is the source, IC202 A13 and FPGA D14 listen |
| AMS | out, to 7/8 | p.86: in |
| NASBS | out, to 7/8 | p.86: in |
| HF_FILS | out, to 3/8 | not drawn on p.82 |
| SCS_ADC | in, from 2/8 | p.81: out (IC202 A10) |
| RBT_CK_IF, RBT_DO_IF, RBT_CS_IF | bidirectional | p.81: bidirectional |
| RBT_DI_IF | out, to 2/8 | p.81: out, to 4/8. The sheets disagree |
| RBT_DI_DV | out | p.84: in |
| RBT_CK_DV, RBT_DO_DV, RBT_CS_DV | in | p.84: out |
| RBT_DO, RBT_CK, RBT_CS | bidirectional | p.85: bidirectional |
| RBT_DI, RBT_ST, RBT_BT | out | p.85: in |
| RBT_CFG | in | p.85: out |

SCEN's source on p.83 must be one of the unnamed stubs: one of the 27 FPGA balls, or IC551 pin 4
(the buffered TDO). The drawing does not say which.

## 5. Statements in our files against the drawing

### 5.1 Contradicted by the drawing

| # | File, line | Statement | Drawing |
|---|---|---|---|
| 1 | SPEC 0 | "on p.83 those 26 balls end in short stubs with no net name" | 27: N1 (DIFFIO_L13n) is also a stub |
| 2 | SPEC 1, bank 2 | "J2, J1, P2, P1 ... hidden (stubs)" and "exactly 8 data + DCO (bank 3) and CSB/SCLK/SDIO/OR (4 more balls)" | five balls in bank 2; the count argument no longer closes |
| 3 | M2_DISCOVERY, purpose and rule 1 | "26 balls of IC521 end under the shield cans", "Hidden balls (26)", "72 I/O balls" not used | 27 hidden; N1 is one of the 72 |
| 4 | STATUS, confirmed list | "26 FPGA balls end under the shield cans ... bank 2: J2 J1 P2 P1 (4)" | 27; bank 2 has 5 |
| 5 | SPEC 1, bank 1 | "C1, D2, E2, E1, F3, F1 \| DATA1/ASDO, FLASH_nCE, DIFFCLK_0p/n, VREFB1N0, IO \| not connected" | the crossed IO ball is B1; F1 is ground |
| 6 | SPEC 1, bank 6 | "E15..D15 (11 balls)" | 10 crossed balls |
| 7 | SPEC 1, bank 8 | "B7 \| DIFFIO_T7n \| RBT_CS_IF" | B7 is printed DIFFIO_T9p/DATA4 (A6 is DIFFIO_T7n) |
| 8 | SPEC 1, bank 8 | "A4 \| DIFFIO_T3n \| DSPCS \| in \| CPU P3_0 (RSPI3 SSL)" | DSPCS = P3_1; P3_0 is DSPCK (M2_DISCOVERY 1.2 already notes it) |
| 9 | SPEC 1, bank 8 | "DCCLK2_P: IC501 TPS62300 MODE/SYNC (1R8V), also to p.1/8 and p.2/8; DCCLK2_N: IC502 TPS62300 MODE/SYNC (FPGA1R0V)" | DCCLK2_N feeds IC501 and IC502; DCCLK2_P feeds IC41 (p.80) and IC201 (p.81) |
| 10 | M2_DISCOVERY 2.3 | "`DCCLK2_P` goes to IC501 (TPS62300, 1R8V) MODE/SYNC and `DCCLK2_N` to IC502 ... [C]" and table rows F8, E8 | as row 9 |
| 11 | M2_DISCOVERY 2.3 | "with MODE/SYNC at the weak pull-up level and no clock" | each MODE/SYNC and SYNC input has a 100k pull-down (R2, R7, R45, R203, R504, R507): a divider level, not the pull-up level |
| 12 | M2_DISCOVERY 2.3 | "A **floating** MODE/SYNC would be worse ... So the four DCCLK balls must not be plain tri-state" | the nets do not float without the FPGA; plain tri-state gives a solid low |
| 13 | M2_DISCOVERY 2.2 | "a pull-up that cannot fight anything" (stock outputs, rule 3) | it works against the pull-downs on the four DCCLK nets and on NASBS (R1086) |
| 14 | SPEC, "Not on IC521" | "`SCEN` ... to the CPU (P1_7, no pull resistor)" | R826 47k pull-up to 3R3V on p.85 |
| 15 | SPEC 0 | "The board views (pp.8-10) also only say 'under the shield case'" (as the reason nothing more is known) | pp.61 / 63 / 65 show IC401, IC471, R477..R479, R491..R493, R521..R525 and their copper (section 2.3) |
| 16 | SPEC 2, last paragraph | "The block diagram shows two ADC -> FPGA buses, one bidirectional bus (SDIO) and two FPGA -> ADC lines" | one bus ADC -> FPGA, one bus FPGA -> ADC, two single lines FPGA -> ADC |
| 17 | SPEC 1, intro | "'22R' ... marks the driver end of most nets" | FRM, BCLK and MCLK have 22 ohm at every end; DSPCK / DSPCS / DSPR and PSVS have it at the CPU only |
| 18 | M2_DISCOVERY 1.2 | "with three other inputs on the net" (FRM) | six pins on five parts (section 3.1) |
| 19 | M2_DISCOVERY 2.5, row A3 | "all other loads are clock slaves held in reset" | the two AK4951 are on the net and are not held in reset by the CPU |
| 20 | M2_DISCOVERY 2.4 | "AMS high keeps Q1056 (PNP digital transistor) off" (as the whole effect) | AMS also drives the gate of Q1054 (N-channel): AMS high switches it on. No transmit path is involved |

### 5.2 Tagged confirmed, not confirmable in the drawing

| # | File | Statement | Why not |
|---|---|---|---|
| 1 | SPEC bank 1, bank 7 | H2 / A11 RBT_DI -> "IC553 SO (pin 2)"; B10 RBT_CS -> "IC553 CE# (pin 1)" [C] | pins 1 and 2 are unnamed stubs (4.4) |
| 2 | SPEC bank 1 | JTAG buffers "to the JTAG pads" [C] | no pad or connector drawn (4.2) |
| 3 | SPEC bank 7 | C9 RBT_DI_IF "out" [C net] | p.83 and p.81 give opposite directions |
| 4 | M2_DISCOVERY rule 3 | RBT_DI_IF among the "nets whose only driver is the FPGA" | same |
| 5 | SPEC 0, STATUS | "RX ADC = AD9266", "TX DAC = AD9706BCP" [C from photos / board marking] | not in the manual at all; the layout only shows two 32-pin QFN, IC471 and IC401 |
| 6 | SPEC 0 | "X411 = 64.512 MHz ... p.77 block diagram and p.82" | the frequency is on p.77 only; p.82 prints CR-1089 |
| 7 | SPEC bank 4, STATUS | "T9 ... clk_sys ... C that IC412 feeds the FPGA" | confirmed on p.77 only; on p.82 R420 just enters the TX DAC box. T9 as the ball: supported by the layout, not by the schematic |
| 8 | M2_DISCOVERY 1.2 | FRM: "The FPGA is the only driver of that net in the stock design: every other load is a frame-clock slave" | the arrows agree; that the SHARC and DV-DSP pins are never outputs is a firmware fact |
| 9 | SPEC bank 6 | "MSEL[2:0] = 100" as passive serial | wiring confirmed, meaning not on the drawing (already tagged G) |

### 5.3 Guesses in SPEC that the drawing confirms

- RBT_DO_IF = IC202 DPI_P01 (J1), RBT_DI_IF = DPI_P02 (K1), RBT_CK_IF = DPI_P03 (J2), RBT_CS_IF =
  DPI_P04 (K2): all four as guessed (crop `p81 230 620 300 170`).
- DFX_TXIF = DAI_P03 (L1).
- SCS_ADC is an IC202 output (A10), HSK0 is an FPGA input.
- The clock copy for the FPGA is a 3.3 V CMOS signal.

## 6. What the schematic does not show at all

- The ADC, the DAC, their part numbers, their pins and every net between them and the FPGA.
- Which of the 27 stub balls carries what (clock, DCO, data order, ADC control, the fifth bank-2
  ball N1).
- Where HF_FILS, DACTLS, SCS_DAC, RBT_DO_IF and RBT_CK_IF end inside the ADC / DAC blocks.
- The source of SCEN.
- The nets of IC553 pins 1 and 2, and of IC551 pin 4.
- Any JTAG connector or pad.
- R521..R525, R477..R479, R491..R493 (seen only on the layout).

## 7. Not checked

- Vendor data: pin states of the ADSP-21478 and TMS320C5517 in reset, the AK4951 default mode, the
  MSEL table, the weak pull-up range, TPS62300 / TPS62110 / ADP2370 sync input thresholds, the
  AD9706 and AD9266 pin order. All marked "recalled" above.
- The layout reading of section 2.3 was done on p.61 (B-8984G) only, not repeated on p.63 / p.65,
  and only on the visible layer.
- DRESDD, DSP_PD and the sub-CPU side beyond the three FP pins.
- RTL, simulation and build were not run or re-read; only the pin files and documents were compared.

## 8. Hardware facts from the first loads on the radio (added 2026-12-08)

Tag **[M]** = measured on the owner's radio; details and numbers in M2_DISCOVERY 11 and STATUS.md.

| Item of section 2 / 6 | Before | Now |
|---|---|---|
| T9 = the FPGA's clock ball (2.3: widest trace, no array) | layout reading | **[M]** a clock on T9 (64.466 .. 64.531 MHz within the probe's 1 ms gate resolution; nominal 64.512 MHz) |
| T8 = AD9266 DCO (2.3: via, R477 at IC471) | layout reading | **[M]** a clock on T8 with the same count as T9 (±1 in 64.5 million); DCO role still [L] (re-viewed `p61 640 440 150 150 700`) |
| Bank-3 balls through R478 / R479 to IC471 = ADC data | layout reading | **[M]** all eight carry, or hold, ADC-like data: R3 and R6 complementary every sample, T6 / R7 / T7 noise, T3 / R5 / T5 static |
| ADC order "the design's or exactly reversed" (2.3) | open | **[M, inference] reversed: R3 = D15_D14 ... T7 = D1_D0**, offset binary near mid-scale; the full design's .qsf follows |
| Banks 4 / 5 (IC401, DAC) and bank 2 (J2 J1 N1 P2 P1) | stubs | **[M]** static while the FPGA only listens (no FPGA pull): **all 12 DAC balls and J2 / J1 / P2 high, P1 / N1 low** (DISC.BIN, M2_DISCOVERY 11.3a). J2 / J1 high contradicts the AD9266's SCLK / SDIO pull-downs: a board pull-up or another driver holds them. The full design no longer drives any of these balls |
| Sync nets DCCLK1_P/N, DCCLK2_P/N, NASBS with no FPGA driver | 100k pull-downs drawn | **[M]** low and still in 256 polls: the drawing holds |

Found on the CPU side by the full design's load (not a schematic fact, recorded because it decides
how the FPGA must read DSPCS / DSPCK / DSPR, nets of 3.2): the CPU's RSPI3 negates DSPCS between
the four bytes of every command word (SPCMD0 0xE70C). SPEC 4.4.
