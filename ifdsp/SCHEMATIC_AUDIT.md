# IF-DSP (IC202 ADSP-21478) against the service manual schematic, pin by pin

Audit of 2026-12-07. Read-only: nothing in the programs or the other documents was changed.
Source: the IC-705 service manual PDF (a local copy, not published), looked at as images with `tools/smview.sh crop`
(crops under `out/sm/`, named `p<page>_<x>_<y>_<w>_<h>_<dpi>-<page>.png`; regions in points, page A3
1190 x 842). Every pin below was read off a crop by eye; the word list was only used to find regions.
"Crop 81 240 252 135 100" means `tools/smview.sh crop 81 240 252 135 100 600`.

Marks: **MATCH** = our files say the same; **MISMATCH** = our files say something else; **NIF** = in the
drawing, not in our files; **NIS** = in our files, not in the drawing (cannot be confirmed from it).
"Data sheet" = a fact the drawing cannot give; no network was used, so none of those were looked up.

## 0. Summary

- Sheets (verified titles): p76 / p77 block diagrams 10-1 / 10-2; p80 MAIN 1/8 (power, connectors);
  **p81 MAIN 2/8 (IF-DSP, codecs, AF)**; **p82 MAIN 3/8 (ADC / DAC)**; p83 MAIN 4/8 (FPGA); p84 MAIN 5/8
  (DV-DSP); p85 MAIN 6/8 (main CPU); p86 7/8 (sub-CPU); p87 8/8 (Bluetooth / USB).
- **p82 hides the converters.** The sheet contains two empty dashed boxes, "TX DAC BLOCK" and "RX ADC
  BLOCK". No ADC, DAC or attenuator part, no pin name and no pull resistor of those circuits is printed
  anywhere in the manual (p77 shows the same two boxes; the manual's parts pages list no electrical
  parts). Everything our notes say about "AD9266 / AD9706" is NIS.
- 57 signal pins of IC202 are connected. 51 MATCH our files, 6 (JTAG) are NIF, **0 pin MISMATCH**.
  The earlier notes (`docs/ref/sharc.md`, `ak4951.md`, `docs/RX_CONTROL.md`) were evidently made from
  this drawing and are right pin for pin. Two "guesses" are now settled: AFOS = ball E3 (ADDR5) with a
  4.7 k pull-down, CLK_CFG0 = 0 through R214.
- What the drawing adds and our IF-DSP files do not say (section 7): `RBT_CS_IF` is wired to **two**
  IC202 balls (DPI_P04 and ADDR0); `RBT_DO_IF` and `RBT_CK_IF` (the primary SPI data and clock) also go
  to the converter sheet; `SCS_ADC` goes to the **FPGA** (ball C14), not to sheet 3/8; the dedicated
  FLAG0..FLAG3 balls are not connected, so our boot kernel's FLAG2 write does not reach `HSK0`.

## 1. Every connected pin of IC202 (ADSP-21478BBCZ, 196 balls)

Symbol reading rule on this sheet: top / bottom edge - the ball number is printed left of its wire, the
name is centred on the wire; left / right edge - the ball number is printed above its wire, the name on
the wire's level. Checked on each edge against wires that end in an X (not connected).

### 1.1 AMI pins used as flags (crops 81 240 252 135 100; 81 365 252 140 100; 81 120 350 200 135)

"Ours" = `ic705_dsp.inc` lines 44-50 (FLAGS_INIT 0x2FEBFEE9: value bit 2n, output enable bit 2n+1),
`CONTRACT.md` 1.4, `docs/ref/sharc.md` 5. The relation FLAG0-7 = DATA0-7, FLAG8-15 = ADDR0-7 (SYSCTL
0x600000) is a data-sheet / hardware-reference fact; the drawing is consistent with it (15 nets, 15 flags).

| Ball | Symbol name | Net | Parts on the net at IC202 | Goes to | Ours (flag, direction, start level) | Mark |
|---|---|---|---|---|---|---|
| B14 | DATA0 | PSVS | none | also ball M2 (DPI_P12); MAIN 6/8 CPU J3 = P7_3 through R734 22 R (p85); FPGA sheet | FLAG0, input | MATCH |
| A12 | DATA1 | HSK1 | R218 22 R series; **R332 220 k to 3R3V** | CPU K2 = P7_7 | FLAG1, out, low then high | MATCH |
| A13 | DATA2 | HSK0 | R217 22 R series; **R331 220 k to 3R3V** | CPU K3 = P7_6; **FPGA D14** (p83) | FLAG2, out, low | MATCH |
| A11 | DATA3 | RTD | R219 22 R series; **R209 100 k to 3R3V** | CPU AA9 = P0_5 | FLAG3, out, high | MATCH |
| B8 | DATA4 | TXFS | none | p82: R441 1 k, C441 1 nF, IC441 pin 1 VCTL3 | FLAG4, out, low | MATCH |
| B11 | DATA5 | RXTHRUS | none | p82: R442 1 k -> IC441 pin 7 VCTL1; R452 1 k -> IC442 pin 1 VCTL3 | FLAG5, out, high | MATCH |
| B10 | DATA6 | SCS_DAC | none | sheet 3/8, not drawn there (hidden block) | FLAG6, out, high | MATCH (pin) |
| A10 | DATA7 | SCS_ADC | none | **FPGA ball C14** (p83 IOBANK_7 DIFFIO_T24n); not on sheet 3/8 | FLAG7, out, high | MATCH (pin); destination NIF |
| B1 | ADDR0 | RBT_CS_IF | none | **same net as ball K2 (DPI_P04)**; FPGA (bidirectional port) | FLAG8, out, high | MATCH (pin); double pin NIF in inc / CONTRACT |
| D3 | ADDR1 | SCS_ATT | R215 22 R series, C232 100 pF to GND | p82: straight into the hidden RX ADC BLOCK | FLAG9, out, low | MATCH (pin) |
| C1 | ADDR2 | RXATTS | R216 22 R series | p82: R444 1 k -> IC441 pin 5 VCTL2; R451 1 k -> IC442 pin 7 VCTL1 | FLAG10, out, low | MATCH |
| C2 | ADDR3 | PDN_CODEC1 | none (no pull) | R253 1 k -> IC251 pin 8 PDN | FLAG11, out, high | MATCH |
| D2 | ADDR4 | PDN_CODEC2 | none (no pull) | R301 1 k -> IC301 pin 8 PDN | FLAG12, out, high | MATCH |
| E3 | ADDR5 | **AFOS** | **R204 4.7 k to GND** | IC273 pin 2 SHUTDOWN, direct | FLAG13, out, high ("guess") | MATCH, guess settled |
| D1 | ADDR6 | DACTLS | none | sheet 3/8, not drawn there (hidden block) | FLAG14, out, low | MATCH (pin) |
| E2 | ADDR7 | - | X (not connected) | - | FLAG15 input | MATCH |

Not connected (X): the dedicated flag balls **FLAG0 F13, FLAG1 B13, FLAG2 E14, FLAG3 C12**; DATA8-15;
ADDR8-23; AMI_RD, AMI_WR, AMI_ACK, MS0, MS1; SDCLK, SDCAS, SDRAS, SDWE, SDCKE, SDDQM, SDA10.

### 1.2 DPI pins (crops 81 495 480 165 135; 81 245 612 130 160; 81 365 612 135 160; 81 480 600 150 170)

"Ours" = `ic705_dsp.inc` 132-150, `sharc.md` 3-5.

| Ball | Name | Net | Parts | Goes to | Ours | Mark |
|---|---|---|---|---|---|---|
| J1 | DPI_P01 | RBT_DO_IF | R233 22 R, C233 100 pF | FPGA D9 (R526 22 R), bidirectional port; **sheet 3/8 (ADC/DAC)** | primary SPI data (boot: MOSI in; ICOM master: MOSI out) | MATCH; branch to 3/8 NIF |
| K1 | DPI_P02 | RBT_DI_IF | R236 22 R | FPGA C9 (R527); not to 3/8 | primary SPI MISO | MATCH |
| J2 | DPI_P03 | RBT_CK_IF | R234 22 R, C234 100 pF | FPGA, bidirectional port; **sheet 3/8** | primary SPI clock | MATCH; branch to 3/8 NIF |
| K2 | DPI_P04 | RBT_CS_IF | direct | same net as ball B1 (ADDR0); FPGA, bidirectional | SPIDS / chip select | MATCH |
| K3 | DPI_P05 | DSPCK | direct | CPU AB6 = P3_0 (R704 22 R); FPGA | SPIB clock in | MATCH |
| L4 | DPI_P06 | DSPCS | **R239 100 k to 3R3V** | CPU AA7 = P3_1 (R705); FPGA | SPIB select in | MATCH |
| M4 | DPI_P07 | DSPX | R243 22 R; **R328 220 k to 3R3V** | CPU AA6 = P3_3 | SPIB MISO out, driven | MATCH |
| L3 | DPI_P08 | DSPR | direct | CPU Y7 = P3_2 (R706); FPGA | SPIB MOSI in | MATCH |
| K4 | DPI_P09 | - | X | - | not used | MATCH |
| L2 | DPI_P10 | SCL2 | R238 22 R; R240 10 k to 3R3V | R304 22 R -> IC301 pin 9 | TWI bus 2 clock (ICOM); our programs leave it an input | MATCH |
| M5 | DPI_P11 | SDAT2 | R225 22 R; R231 10 k to 3R3V | R305 -> IC301 pin 10 | TWI bus 2 data; input | MATCH |
| M2 | DPI_P12 | PSVS | direct | same net as ball B14 | input (SRU2 enable field 0) | MATCH |
| M1 | DPI_P13 | SCL | R226 22 R; R230 10 k to 3R3V | R254 -> IC251 pin 9 | hardware TWI clock | MATCH |
| N1 | DPI_P14 | SDAT | R222 22 R; R229 10 k to 3R3V | R255 -> IC251 pin 10 | hardware TWI data | MATCH |

### 1.3 DAI pins (crops 81 495 355 165 130; 81 495 480 165 135; 81 365 612 135 160)

"Ours" = `ic705_dsp.inc` 97-131 (decoded here: SRU_CLK = code 3 = DAI_PB04 for every SPORT, SRU_FS =
code 13 = DAI_PB14; data inputs 0A P11, 3A P07, 3B P19, 4A P01, 4B P06, 5A P08, 5B P09; pin sources
P02 = 47, P03 = 24, P05 = 44, P10 = 45, P12 = 22, P13 = 25, P20 = 46; pin enables high on P02, P03, P05,
P10, P12, P13, P20 and low on every pin the drawing shows as an input) and `sharc.md` table 5. The
decode assumes 5-bit clock / frame fields, 6-bit data-input and enable fields and 7-bit pin-source
fields (from memory of the hardware reference, not looked up); it reproduces `sharc.md`'s table exactly.

| Ball | Name | Net | Series R | Goes to | Ours | Mark |
|---|---|---|---|---|---|---|
| N6 | DAI_P01 | DFR_RXIF | - | FPGA | SPORT4A in | MATCH |
| N8 | DAI_P02 | DCX_REC | R221 22 | CPU B22 = P2_10 | SPORT7B out | MATCH |
| L1 | DAI_P03 | DFX_TXIF | R237 22 | FPGA | SPORT2A out (never enabled; the pin is driven) | MATCH |
| L14 | DAI_P04 | BCLK | R246 22 | FPGA (also CPU D20 = P2_8, codecs, DV-DSP) | clock in for all SPORTs | MATCH |
| M12 | DAI_P05 | DCX_LAN | R224 22 | CPU E20 = P2_6 | SPORT6A out | MATCH |
| M11 | DAI_P06 | DFR_WFM | - | FPGA | SPORT4B in | MATCH |
| M8 | DAI_P07 | DFR_SCIF | - | FPGA | SPORT3A in | MATCH |
| M13 | DAI_P08 | DDR_DVO | R245 22 | p84 R674 -> IC602 ball L9 McBSP_DX | SPORT5A in | MATCH |
| N11 | DAI_P09 | DCR_PLAY | - | CPU E19 = P2_11 (R736 22) | SPORT5B in | MATCH |
| L11 | DAI_P10 | DCX_FMT | R228 22 | CPU L3 = P7_10 | SPORT6B out | MATCH |
| J12 | DAI_P11 | DAR_MIC2 | R235 22 | R307 -> IC301 pin 12 SDTO | SPORT0A in | MATCH |
| M14 | DAI_P12 | DAX_DET2 | R223 22 | R306 -> IC301 pin 11 SDTI | SPORT1A out | MATCH |
| P7 | DAI_P13 | DAX_DET1 | R220 22 | R256 -> IC251 pin 11 SDTI | SPORT2B out | MATCH |
| N14 | DAI_P14 | FRM | R244 22 | FPGA (also CPU C21 = P2_9, codecs, DV-DSP) | frame in for all SPORTs | MATCH |
| P6 | DAI_P19 | DAR_MIC1 | - | R257 -> IC251 pin 12 SDTO | SPORT3B in | MATCH |
| L12 | DAI_P20 | DDX_DVI | R227 22 | p84 R671 -> IC602 ball M10 McBSP_DR | SPORT7A out | MATCH |

Not connected: DAI_P15 K14, P16 K12, P17 L13, P18 K13.

### 1.4 Clock, reset, straps, JTAG, supplies (crops 81 255 170 260 95; 81 100 230 180 130; 81 120 480 200 135; 81 245 612 130 160; 81 85 455 270 330; 81 480 165 200 130; 81 45 105 330 110)

| Ball | Name | Net / parts | Ours | Mark |
|---|---|---|---|---|
| F1 | CLKIN | MCLK, direct, from the FPGA sheet (no frequency printed) | CLKIN = MCLK 12.288 MHz | MATCH (source); frequency NIS |
| G1 | XTAL | X | not connected | MATCH |
| B5 | RESET | DRESD; **R325 47 k to 3R3V**; CPU J1 = P7_5 | DRESD = P7_5 | MATCH |
| B3 | BOOT_CFG0 | R213 47 k to GND | 0 | MATCH |
| F3 | BOOT_CFG1 | R205 47 k to GND | 0 | MATCH |
| H12 | BOOT_CFG2 | R232 47 k to GND | 0 | MATCH |
| B2 | CLK_CFG1 | R208 47 k to 3R3V | 1 | MATCH |
| D4 | CLK_CFG0 | **R214 47 k to GND** | 0, marked [G] in `sharc.md` 115 | MATCH, guess settled |
| B12 | TRST | DSTRST; R211 4.7 k to GND | - | NIF |
| B4 / C7 / C8 / C11 / C10 | TMS / TCK / TDI / TDO / EMU | DSTMS / DSTCK / DSTDI / DSTDO / EMU: enter a bus, no destination drawn on any sheet (no header symbol) | - | NIF |
| J11, J10 | VDD_RTC, VSS_RTC | 3.3 V rail, GND; RTXI H14 / RTXO G14 X | RTC not used | MATCH |
| D5-D11, E4, E11, F11, G11, H11 | VDD_EXT | IFDSP3R3V = 3R3V through EP201 (MPZ1608S221A), C203 100 uF, C204 10 uF, C205-C212, C220-C223 0.1 | - | - |
| E5-E10, F10, G5, G10, H5, H10, J5, K5, K10, L5-L10 | VDD_INT | IFDSP1R2V = IC201 TPS62300DRC (from H5R3V, **EN = PWRS**, MODE/SYNC = DCCLK2_P with R203 100 k to GND) through EP202; C213 100 uF, C214-C219, C224-C231 0.1 | 1.2 V switched by PWRS (`RX_CONTROL.md` 77) | MATCH |
| A1, A14, F6-F9, G4, G6-G9, H6-H9, J6-J9, K6-K9, K11, P1, P14 | GND | ground | - | - |

Not connected: WDT_CLKIN C14, WDT_CLKO D14, WDTRSTO P5, RTCLKOUT C3, RESETOUT/RUNRSTIN J4, all SR_*
balls, NC F4 / F5.

## 2. Boot and clock strapping as drawn

- **BOOT_CFG2-0 = 000**, three 47 k pull-downs (R232, R205, R213). Our files call this "SPI slave boot":
  the code table is a data-sheet fact. The wiring fits it: DPI_P01..P04 are the boot ROM's default SPI
  pins and all four go to the FPGA.
- **CLK_CFG1-0 = 10** (R208 up, R214 down). Our files say x16 at reset: data-sheet table.
- **CLKIN = MCLK**, a direct wire from the FPGA sheet's MCLK port (FPGA ball A2 according to the FPGA
  audit; not re-read here). XTAL is open. **No frequency is printed** for MCLK, BCLK or FRM on any
  sheet; p77 only prints the FPGA's TCXO X411 64.512 MHz. 12.288 MHz stays an inference.
- **RESET = DRESD**, main CPU P7_5, with R325 47 k **pull-up** to the switched 3R3V rail: with P7_5 not
  driven the DSP is out of reset as soon as 3R3V is up.
- **RBT_DO_IF / RBT_DI_IF / RBT_CK_IF / RBT_CS_IF** = DPI_P01 / P02 / P03 / P04. Port symbols: p81 draws
  RBT_DI_IF as an output of the DSP sheet, p83 draws it as an output of the FPGA sheet (they contradict
  each other; CK, DO, CS are bidirectional on both). The port arrows are therefore not evidence of
  direction (p81 also draws PSVS and RTD as outputs to the CPU and MICPTT as an input).
- **HSK0 = ball A13 (DATA2 / FLAG2)**, R217 22 R, R331 220 k pull-up; to CPU P7_6 and to FPGA D14.
  **HSK1 = ball A12 (DATA1 / FLAG1)**, R218 22 R, R332 220 k pull-up; to CPU P7_7.
  So both read **high** while the SHARC is in reset or in its boot ROM (settles CONTRACT.md 3 item 6:
  external pull-ups exist, also R209 100 k on RTD).
- **Emulator / JTAG:** TRST is held low by R211 4.7 k; the other five lines have names (DSTMS, DSTCK,
  DSTDI, DSTDO, EMU) and end in a bus without a drawn destination. No header is drawn; if pads exist
  they are not in the manual.

## 3. Codecs IC251 and IC301 (both AK4951AEN, 32 pins + pad 33) (crops 81 630 205 260 150; 81 630 475 260 165; 81 640 340 260 140; 81 640 630 260 110)

The symbol has **no address pin** (no CAD0): the I2C address is fixed in the part (data sheet), which is
why the board uses two separate buses. Both buses are **hardware TWI pins routed by SRU2** (DPI_P13 / P14
and DPI_P10 / P11), not bit-banged flags; each line has a 10 k pull-up to 3R3V and 22 R at both ends.
Nothing else is on either bus: no part with a second address (the "0x18" target of ICOM's program) is drawn.

| Pin | IC251 (speaker / microphone) | IC301 (USB / Bluetooth) |
|---|---|---|
| 1 LIN3 | X | X |
| 2 RIN2, 3 LIN2, 4 MPWR2 | test points CP253, CP252, CP251 | test points CP303, CP302, CP301 |
| 5 MPWR1 | test point CP256 | X |
| 6 RIN1/DMCLK | C252 1 uF <- EP253 <- MIC jack J251 (microphone) | USB_MOD from sheet 8/8 |
| 7 LIN1/DMDAT | test point CP255 | BT_MOD from sheet 8/8 |
| 8 PDN | R253 1 k <- PDN_CODEC1 (IC202 C2, ADDR3 = FLAG11); no pull | R301 1 k <- PDN_CODEC2 (IC202 D2, ADDR4 = FLAG12); no pull |
| 9 SCL / 10 SDA | R254 / R255 22 R <- SCL / SDAT (DPI_P13 / P14) | R304 / R305 <- SCL2 / SDAT2 (DPI_P10 / P11) |
| 11 SDTI | R256 <- DAX_DET1 (DAI_P13) | R306 <- DAX_DET2 (DAI_P12) |
| 12 SDTO | R257 -> DAR_MIC1 (DAI_P19) | R307 -> DAR_MIC2 (DAI_P11) |
| 13 LRCK / 14 BICK / 15 MCKI | R258 / R259 / R260 <- FRM / BCLK / MCLK (FPGA) | R308 / R309 / R310, same nets |
| 16 TVDD, 18 SVDD, 28 AVDD | 3R3V through EP251 | 3R3V through EP301 |
| 21 DVDD | 1R8V | 1R8V |
| 19 SPN/ROUT | test point CP254 | C305 -> USB_AF (R311 22 k is a load to ground, not in series) |
| 20 SPP/LOUT | C274 1 uF -> IC271 -> IC273 (speaker path) | C306 -> BT_AF (R312 22 k to ground) |
| 22 HPL | R252 4.7 R -> SP jack tip node (after C283) | test point |
| 23 HPR | R251 4.7 R -> EP272 -> SP jack second contact | test point |
| 32 RIN3/BEEP | X | X |
| 17, 25, 29 VSS, 24 VEE, 26/27 CP/CN, 30 VCOM, 31 REGFIL, 33 | ground, C254-C260 | ground, C307-C312 |

Rails: 3R3V is IC41 (TPS62300, p80) from H5R3V, 1R2V is IC201 with EN = PWRS (p81); `RX_CONTROL.md` 77
says all of 3R3V / 1R8V / 5R3V / 1R2V are switched by PWRS = P7_15. Re-read here only for IC201 (EN =
PWRS, certain) and IC41 (EN through R44 0 R to a line shared with IC31's CE; followed at 200 dpi only).
Microphone bias: IC261 NJM2831F09 enabled by MICBS (from sheet 1/8) with Q261 / Q262, Q251 / Q252; no
DSP pin takes part. MICPTT goes from the jack side to the main CPU; MUDL likewise.

## 4. Speaker amplifier and analogue audio (crops 81 850 345 260 115; 81 640 340 260 140; 81 840 225 290 125; 81 120 350 200 135)

- **IC273 TPA0211DGN pin 2 is printed "SHUTDOWN"** (no bar is printed over it on this symbol). Its net is
  **AFOS**, a direct wire (no series resistor, no part at the amplifier) to **IC202 ball E3 = ADDR5**,
  with **R204 4.7 k to GND** at the DSP. Under SYSCTL 0x600000 ADDR5 is FLAG13 (data-sheet relation).
- Level with the DSP in reset: **low** (4.7 k pull-down; the DSP pin would have to source 0.7 mA to
  defeat it). Whether low means "shut down" is the TPA0211 data sheet's statement, not the drawing's.
  The circuit argues for it: a strong pull-down on an enable that the DSP must actively raise, and
  ICOM's steady FLAGS value has FLAG13 high. So: **amplifier off while the DSP is in reset, on when the
  program drives AFOS high** - our FLAGS_INIT (FLAG13 output high) switches it on with the first FLAGS
  write. Pin placement is no longer a guess; polarity needs one line of the data sheet.
- Other pins: 1 IN <- R279 33 k <- C278 10 uF <- R278 100 R <- IC271 pin 1; 3 VDD = **5R3V through Q291**
  (RUM002N02 as a follower, gate from R291 100 k / R292 1 k / C291 + C292 2 x 10 uF: a slow supply ramp
  of about 2 s, not controlled by any logic line); 4 BYPASS: C281, and reference for IC271 through R272
  1 k; 5 VO+ -> C283 220 uF -> EP273 -> jack tip, R285 1 k to ground; 8 VO- -> SPE, R288 1 k to ground;
  6 SE/BTL -> the jack's switch contact node, R282 10 k + R281 10 k to VDD; 7 / 9 ground.
- **SP jack J271:** the switch contact (closed to the tip without a plug) is the node of SPO (internal
  speaker, to J71 on p80) and SE/BTL. Without a plug the speaker sits between VO+ (through C283) and VO-
  and SE/BTL is held low through R285: bridge mode. A plug opens the contact: the speaker is cut and
  SE/BTL rises. EXTSPK (through R286 / D271 / D272) goes to the sub-CPU sheet. The codec's HPL / HPR
  also reach the jack through 4.7 R (tip node and second contact). All analogue, no DSP pin.
- **IC271 TLV9002** (supply 5R3V through R271 100 R): one half is an inverting unity-gain low-pass
  (R274 = R277 = 4.7 k, R276 12 k, C275 1.2 nF, C277 330 pF) from IC251 pin 20 through C274; the other
  half is unused (follower, input grounded).

## 5. Lines towards the RF side (crops 81 790 660 330 110; 82 70 545 320 190; 82 overview; 83 515 490 220 160; 83 960 150 200 160)

| Net | IC202 ball | Destination as drawn | Pulls drawn | State with the DSP in reset |
|---|---|---|---|---|
| TXFS | B8 DATA4 (FLAG4) | p82 R441 1 k + C441 1 nF -> **IC441 NJG1650HB6 pin 1 VCTL3**; IC441 P3 (pin 2) is the path from the TX DAC BLOCK to J441 "To RF" | none | undefined by the drawing (data sheet: pin state / internal pull of DATA4) |
| RXTHRUS | B11 DATA5 (FLAG5) | R442 1 k -> IC441 pin 7 VCTL1; R452 1 k -> IC442 pin 1 VCTL3: the direct path IC441 P1 - C444 - IC442 P3 | none | same |
| RXATTS | C1 ADDR2 (FLAG10), R216 22 R | R444 1 k -> IC441 pin 5 VCTL2; R451 1 k -> IC442 pin 7 VCTL1: the path through the pad R447 // R448 (750 R series), R445 // R446 and R449 // R450 (50 R shunts), roughly 30 dB (computed from the values, not printed) | none | same (data sheet: ADDR2) |
| SCS_ATT | D3 ADDR1 (FLAG9), R215 22 R, C232 100 pF | p82: a wire into the hidden RX ADC BLOCK | none visible | same |
| SCS_DAC | B10 DATA6 (FLAG6) | sheet 3/8, not drawn (hidden) | none visible | same |
| DACTLS | D1 ADDR6 (FLAG14) | sheet 3/8, not drawn (hidden) | none visible | same |
| SCS_ADC | A10 DATA7 (FLAG7) | **FPGA ball C14**, input port of sheet 4/8; it is not in the list of nets to sheet 3/8 | none | same |
| RBT_DO_IF | J1 DPI_P01, R233, C233 | FPGA D9 **and sheet 3/8** (hidden) | none | DPI pin, input at reset |
| RBT_CK_IF | J2 DPI_P03, R234, C234 | FPGA **and sheet 3/8** (hidden) | none | DPI pin, input at reset |

IC442: P2 not connected, VCTL2 grounded, PC (pin 8) with R453 560 k goes into the RX ADC BLOCK. With our
start levels (TXFS low, RXTHRUS high, RXATTS low) exactly one control line per switch is high: IC441 PC -
P1, IC442 P3 - PC, the straight receive path; the transmit port of IC441 is off. That part is consistent
with the drawing (the switch truth table itself is the NJG1650 data sheet's).

**Which SPI.** The list of nets from sheet 2/8 to sheet 3/8 is exactly: DACTLS, RXATTS, TXFS, RXTHRUS,
SCS_ATT, SCS_DAC, **RBT_DO_IF, RBT_CK_IF**. So the serial bus of whatever sits behind SCS_DAC and
SCS_ATT is the SHARC's **primary SPI** (data on DPI_P01, clock on DPI_P03): the same two balls and the
same two wires that go to the FPGA and, through it, to the flash IC553. It is not SPIB (DPI_P05..P08 go
only to the CPU and the FPGA). RBT_DI_IF does not go to sheet 3/8, so that bus is write-only or uses the
data wire in both directions. SCS_ADC ends at the FPGA: either the FPGA passes it (and clock / data) on
to the ADC inside the hidden block, or it is not an ADC chip select at the pin level at all; the drawing
cannot tell. CONTRACT.md 3 item 1's assumption "the primary SPI on DPI P01-P03, the same pins that reach
IC553" is **confirmed for data and clock**.

**Can the converters work unconfigured?** Not answerable: the converter parts, their mode / configuration
pins and their pull resistors are inside the blanked blocks. A data sheet alone does not help either,
because the part numbers are not in the manual; needed is the board itself (part markings, the level of
each converter's mode pins) or ICOM's program (which registers it writes, in which order).

## 6. Links to the main CPU and the DV-DSP (crops 85 510 284 115 82; 85 650 414 115 60; 85 505 163 115 22; 81 920 480 200 180; 84 590 140 110 125; 84 560 255 150 85)

Calibration on p85 (net above its wire, ball above its wire at the symbol, port name on the wire's
level): FRM = C21 = P2_9, BCLK = D20 = P2_8, DSPCK / DSPCS / DSPR = AB6 / AA7 / Y7 = P3_0 / P3_1 / P3_2,
as known.

| Net | IC202 | CPU ball = port | Parts | Mark against our files |
|---|---|---|---|---|
| DSPCK | K3 DPI_P05 | AB6 = P3_0 | R704 22 R | MATCH |
| DSPCS | L4 DPI_P06 | AA7 = P3_1 | R705 22 R; R239 100 k up | MATCH |
| DSPR | L3 DPI_P08 | Y7 = P3_2 | R706 22 R | MATCH |
| DSPX | M4 DPI_P07 | AA6 = P3_3 | R243 22 R; R328 220 k up | MATCH |
| DCX_REC | N8 DAI_P02 | B22 = P2_10 | R221 | MATCH |
| DCR_PLAY | N11 DAI_P09 | E19 = P2_11 | R736 22 R | MATCH |
| **DCX_LAN** | M12 DAI_P05 | **E20 = P2_6** | R224 | resolves `M_AUDIO.md` 56-57 |
| **DCX_FMT** | L11 DAI_P10 | **L3 = P7_10** | R228 | resolves `M_AUDIO.md` 56-57 |
| HSK0 / HSK1 | A13 / A12 | K3 = P7_6 / K2 = P7_7 | 220 k pull-ups | MATCH |
| DRESD | B5 | J1 = P7_5 | R325 47 k up | MATCH |
| PSVS | B14 and M2 | J3 = P7_3 | R734 22 R | MATCH |
| RTD | A11 | AA9 = P0_5 | R209 100 k up | MATCH |

The four CPU-link pins are DPI_P05..P08; that these are the SHARC's SPIB is the SRU2 routing of the
program, not a property of the balls (any DPI pin can carry it). The second and third audio streams are
resolved **as nets and ports**: P2_6 = DCX_LAN, P7_10 = DCX_FMT, as `RX_CONTROL.md` 97-98 has it. Which
SSIF channel a port belongs to (SSIRxD3 on P2_6, SSIRxD5 on P7_10) is not printed on the CPU symbol
(it shows port names only): RZ/A1H hardware manual.

DV-DSP IC602 (p84): DDX_DVI -> R671 22 R -> ball M10 "McBSP_DR"; DDR_DVO <- R674 <- ball L9 "McBSP_DX";
FRM -> R672 -> M11 "McBSP_FSX" and L12 "McBSP_FSR"; BCLK -> R673 -> L11 "McBSP_CLKR" and L10
"McBSP_CLKX". No other net joins IC202 and IC602. No pull on PSVS is drawn on p81 (p85 not checked
for one beyond the series resistor R734).

## 7. Statements against the drawing

### 7.1 Contradicted by the drawing

1. `docs/RX_CONTROL.md` 57: "3/8 = p83 (FPGA)". p83 is MAIN UNIT **4/8**; 3/8 is p82 (ADC / DAC).
2. `ifdsp/docs/ref/sharc.md` 251 and `sharc_core.md` 1060: "AK4951 CAD0 = 0". The drawn AK4951AEN has no
   CAD0 pin (`ak4951.md` 14 already says the address is fixed).
3. `ifdsp/docs/ref/sharc_core.md` 1062: "pull-ups on the PDN lines [G]". No pull resistor is drawn on
   PDN_CODEC1 or PDN_CODEC2 (only the 1 k series resistors R253 / R301). If ICOM's program reads them
   high as straps, that level comes from inside IC202 (data sheet), not from the board.
4. `ifdsp/CONTRACT.md` 67: SCS_ADC is listed with the lines that reach the converters. As drawn it goes
   to the FPGA (C14) and not to sheet 3/8.
5. `ifdsp/tools/sharc/examples/boot_kernel.asm` 40 (`BIT SET FLAGS 0x30`, "FLAG2 output, high: ready
   for the stream") and 95 / 99: the kernel drives FLAG2 without having written SYSCTL. The FLAG2 ball
   (E14) is not connected; HSK0 is on DATA2 (A13), which is a flag only after SYSCTL 0x600000. Unless the
   boot ROM leaves the flags on the AMI pins (data sheet / hardware reference), the kernel's HSK0 pacing
   does not reach the CPU. Harmless today: R331 holds HSK0 high ("go on") and mkldr.py emits no zero-fill
   block; it is wrong as soon as one is emitted.
6. `diag/M_AUDIO.md` 29-30 and `ifdsp/docs/ref/ak4951.md` 27-28: "R311 22k -> USB_AF", "R312 22 k ->
   BT_AF" read as series parts; both are loads to ground.
7. `ifdsp/docs/ref/sharc.md` 139 ("PB02 -> SPI_MISO_I") against the port symbol of RBT_DI_IF on p81
   (drawn as a DSP output): the drawing contradicts itself here (p83 draws it towards the DSP), so this
   is a drawing error, not ours.

### 7.2 Presented as certain, not confirmable in the drawing (NIS)

1. `ic705_dsp.inc` 89, `CONTRACT.md` 25 / 105, `M_AUDIO.md` 16, `sharc.md` 202: MCLK 12.288 MHz, BCLK
   64 fs, FRM 48 kHz, 245.76 MHz. No clock rate is printed.
2. `CONTRACT.md` 67 "AD9266 / AD9706", 100: the converter types. Blocks are blanked.
3. `ic705_dsp.inc` 46-49, `CUSTOM_DSP.md` 49, `sharc_core.md` 54: FLAGn on DATAn / ADDR(n-8). The drawing
   is consistent with it but does not state it.
4. `CUSTOM_DSP.md` 46-47, `sharc.md` 113-115: "SPI slave boot", "x16 at reset": strap levels confirmed,
   their meaning is the data sheet's.
5. `docs/RX_CONTROL.md` 73, `M_AUDIO.md` 36: AFOS high = amplifier on (pin name printed without a bar).
6. `sharc.md` 251, `CONTRACT.md` 116: an I2C target 0x18. Nothing but the two codecs is on the buses.
7. `docs/RX_CONTROL.md` 97-98, `M_AUDIO.md` 52-57: SSIF channel numbers of P2_6 / P7_10 / P2_8..P2_11.
8. `CONTRACT.md` 20: "the SHARC hears the flash output, not the CPU": FPGA-internal routing.
9. `docs/RX_CONTROL.md` 163-169, `DSP_FPGA_BOOT.md` 62: the FPGA balls of DSPCK / DSPCS / DSPR / PSVS
   (A5, A4, B5, A7) were not re-read here; see the FPGA audit.

### 7.3 Marked as guesses in our files, now settled by the drawing

- `CONTRACT.md` 66, 112-113; `STATUS.md` 33; `sharc.md` 211; `sharc_chip_status.md` 30; `CUSTOM_DSP.md`
  49: AFOS pin = ball E3 (ADDR5), R204 4.7 k to GND, IC273 pin 2. (`RX_CONTROL.md` 73 already had it.)
- `sharc.md` 115 ("CLK_CFG0 = 0 [G]"), `CONTRACT.md` 106: R214 47 k to GND.
- `CONTRACT.md` 22, 23, 117-118; `sharc_core.md` 761: HSK0, HSK1, RTD pull-ups: R331, R332 220 k, R209
  100 k, all to 3R3V.
- `CONTRACT.md` 102: the converter serial bus = primary SPI data / clock (DPI_P01 / P03).
- `diag/M_AUDIO.md` 56-57, 206: P2_6 = DCX_LAN, P7_10 = DCX_FMT.

## 8. Verdict

**Safe as they are** (the drawing agrees): the FLAG0-15 assignment and directions of FLAGS_INIT; TXFS
low / RXTHRUS high / RXATTS low (straight receive path, transmit port off); the SRU table for the DAI
(clock P04, frame P14, RXIF on P01, speaker data on P13, only output nets are driven); SPIB on
DPI_P05..P08 with only DSPX driven; PSVS on FLAG0 and DPI_P12 as inputs; TWI on DPI_P13 / P14 for IC251;
HSK1 / HSK0 idle levels against the pull-ups; SPORT2A (DFX_TXIF) not enabled.

**Must be changed or decided before the program is started on a radio:**

1. **Primary SPI pins (SRU2_PBEN0 = 0x0004C001, SRU2_PIN0 = 0x189D7556, copied from ICOM's master
   set-up).** Read as 6-bit fields, the enable register has the constant "high" in the fields of
   DPI_PB01 and DPI_PB04 and a peripheral enable (code 12) in PB03: RBT_DO_IF and RBT_CS_IF would be
   driven by DPI pins although SPICTL = 0, and RBT_CK_IF floats (no pull is drawn). The drawing makes
   this worse than CONTRACT.md 1.4 assumed: (a) RBT_CS_IF is then driven by two IC202 balls at once
   (DPI_P04 with source code 39 and ADDR0 as FLAG8), plus the FPGA's bidirectional port; (b) RBT_DO_IF /
   RBT_CK_IF are also the converters' serial data and clock, and SCS_ATT is held low by FLAGS_INIT, so a
   floating clock could shift into whatever SCS_ATT selects. Decode the SRU2 fields against the hardware
   reference; make DPI_P01, P02, P04 inputs, give RBT_CK_IF a defined level, and review the SCS_ATT level.
2. **RBT_CS_IF hand-over.** For the SPI-slave boot something must hold RBT_CS_IF (the slave select,
   DPI_P04) low, and no pull-down is drawn: it is the FPGA. board_init then drives the same net high
   from FLAG8 while the CPU has not yet switched the FPGA's route. Whether the two fight during that
   window, and whether RBT_CS_IF floats if FLAG8 is not driven, depends on the FPGA configuration.
3. **Boot kernel HSK0** (7.1 item 5): write SYSCTL before the first FLAGS write, or stop relying on HSK0
   in the kernel.
4. **Codec and amplifier order** (not dangerous, audible): FLAGS_INIT raises AFOS and both PDN lines in
   one write, before any codec register is written. The board holds AFOS low until then; raise it last.

**Not answerable from the schematic** (data sheet, board inspection or measurement):

- ADC, DAC and attenuator: part types, configuration pins, pulls, what SCS_ATT / SCS_DAC / DACTLS do,
  whether the ADC delivers data without a register write, where SCS_ADC goes after the FPGA.
- ADSP-21478: BOOT_CFG / CLK_CFG tables, the flag-to-AMI-pin map, the state and internal pulls of the
  DATA / ADDR balls in reset and before SYSCTL is written (this decides the level of TXFS, the chip
  selects, PDN_CODECx during reset), the SRU2 code tables, the speed grade.
- MCLK / BCLK / FRM rates; what the FPGA does with RBT_*_IF, HSK0, SCS_ADC, PSVS.
- TPA0211 shutdown polarity (one data-sheet line); NJG1650 truth table; AK4951 address and PDN timing.
- RZ/A1H: which SSIF channel P2_6 and P7_10 are.
- JTAG access points.
