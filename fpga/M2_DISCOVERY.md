# M2: "listen-only pin-discovery" bitstream for IC521

Date 2026-12-07. Status: **designed, simulated, fitted. Never loaded into a radio.** Loading it is
milestone M3 (`STATUS.md`), with the owner present.

Revised 2026-12-07 after the schematic audit (`SCHEMATIC_AUDIT.md`): ball N1 added as the 27th
hidden ball (channel 60); no weak pull-up any more on the four DCCLK balls and NASBS, which have
100k pull-downs on the board (2.3); VERSION word 0x4D320240; text corrected where the audit found
it against the drawing. Every corrected board statement was re-checked on a crop and cites it as
`pNN x y w h` (PDF page of the service manual, region in points, `tools/smview.sh crop`).

Revision 3, 2026-12-07 (after the data-sheet check `DATASHEET_CHECK.md`): **AMS is a plain input
too** (expected low; 2.3); VERSION word 0x4D320340; the configuration timing for the M3 probe
is in 2.7; statements the check found partly right or wrong are corrected and tagged [D] with the
document (short names as in DATASHEET_CHECK 0: HB = Cyclone 10 LP handbook 683777, DS = device
data sheet 683251, PCG = pin connection guidelines; all in `docs/datasheets/`).

Purpose: 27 balls of IC521 are drawn on p.83 as stubs with no net name (`SPEC.md` 0, 1); most or
all of them end under the shield cans (ADC AD9266, DAC AD9706, TCXO copy) and the schematic does
not say which is which. This bitstream drives none of them. It
counts edges and samples levels on every ball the board uses, and reports them to the main CPU, so
that the clock ball, the ADC's data clock (DCO) and the ADC data pins can be identified on the real
radio before any design that drives those balls is ever loaded.

Tags: **[C]** confirmed: for board facts, seen on the cited crop of the service manual; for
firmware facts, in `SPEC.md` / `docs/DSP_FPGA_BOOT.md` / `docs/RX_CONTROL.md`; **[L]** read from the
board-layout artwork (SM p.61); **[Q]** read from the Quartus output of this build; **[S]** shown
by simulation here; **[D]** read in a manufacturer's document saved in `docs/datasheets/`
(document and section given; `DATASHEET_CHECK.md` has the quotations); **[R]** recalled from a
vendor data sheet that is still not in the repository (what is left of them: `STATUS.md`);
**[A]** assumption that only the radio can settle; **[G]** guess.

## 1. Design decisions

### 1.1 Clock: the design has no system clock

- The only system clock of the board, the TCXO copy from IC412, arrives on one of the hidden balls
  (T9 is a guess [G], supported by the layout [L]; that a clock copy feeds the FPGA is drawn on the
  p.77 block diagram only, `p77 330 150 240 260` [C]). No named ball carries a
  free-running clock into the FPGA: the audio clocks are FPGA outputs. So there is **no confirmed
  clock ball**.
- Decision: **nothing in the design needs a free-running clock.**
  - Every observed signal clocks its own edge counter (`rtl_m2/disc_chan.v`: two flip-flops for
    the gate, then a ripple chain).
  - The read-out, the control register and the level sampler are clocked by the main CPU's SPI
    clock `DSPCK` (A5 [C]), which only toggles inside a frame.
  - Counters are read when the gate is closed, i.e. when they are static: no clock-domain crossing
    of a running multi-bit value anywhere.
- The Cyclone 10 LP **does have an internal oscillator primitive**, `cyclone10lp_oscillator`
  (ports `oscena`, `clkout`; present in Quartus' `cyclone10lp_atoms.v`, accepted by the fitter for
  the 10CL025 [Q]). It is the oscillator of the error-detection logic: the handbook names an
  "80 MHz internal oscillator" (HB 7.4.2, Table 54) and gives no minimum or maximum for it; the
  user-mode primitive itself is not described in HB / DS / PCG, and the only range printed for an
  internal oscillator is the active-serial DCLK, 20 .. 40 MHz (DS Table 37) [D]. Intel's
  simulation model runs it at 80 MHz. **Nominal 80 MHz, no guaranteed range.** It is used for **one optional
  function only** (the level / pair correlator, section 4.3) and it is itself counted as channel 61,
  so its frequency is measured against the CPU's time base instead of being assumed. If it does not
  run, registers 08..0B stay 0, STATUS bit 2 never follows the gate, and everything else works
  [S: scenario C].
- Absolute frequency comes from the CPU: the gate is opened and closed by two register writes, the
  CPU times them with its own crystal. Ratios between balls need no time base at all (all counters
  see the same gate).
- Confidence: high. It rests on DSPCK being wired to A5, which is [C] on both ends.

### 1.2 Read-out link: DSPCK / DSPCS / DSPR in, FRM out

| Signal | FPGA ball | CPU pin | Evidence |
|---|---|---|---|
| clock | A5 DSPCK | AB6 P3_0 (RSPCK3), R704 22R | [C] `p83 735 465 230 150`, `p85 480 205 160 170`; RX_CONTROL 3 |
| select, low active | A4 DSPCS | AA7 P3_1 (SSL30), R705 22R; R239 100k pull-up at IC202 | same crops, `p81 230 620 300 170` |
| data to the FPGA | B5 DSPR | Y7 P3_2 (MOSI3), R706 22R | same crops |
| data to the CPU | **A3 FRM** (R536 22R at the FPGA) | **C21 P2_9** (SSIWS0), R735 22R; a port input in the probes' pin set, PM2 = 0x87E8 | [C] same crops; RX_CONTROL 1 (P2_9 = FRM, in); DSP_FPGA_BOOT 3.1 |

The three inputs also reach the IF-DSP (K3 DPI_P05, L4 DPI_P06, L3 DPI_P08), which is in reset.
The CPU is their only driver by the port arrows [C per the audit 3.2].

Why FRM for the data back to the CPU:
- It is an **FPGA-sourced net by the drawing**: the off-sheet port arrows of all four sheets that
  carry it point away from the FPGA sheet (`p83 960 150 200 160`: out to 2/8; `p81 920 665 200 90`:
  into 2/8; p.84 and p.85 per the audit 3.1) [C]. It ends on a CPU pin that can be read as a port
  input. No pull resistor is drawn on it.
- **Everything on the net** [C]: FPGA A3 (R536 22R); IC202 N14 DAI_P14 (R244 22R,
  `p81 500 400 200 45`); codecs IC251 and IC301 pin 13 LRCK (R258 / R308 22R,
  `p81 590 250 180 60`); IC602 M11 McBSP FSX and L12 FSR tied together (R672 22R,
  `p84 420 130 300 190`); CPU C21 P2_9 (R735 22R). **Six pins on five parts besides the FPGA**,
  each behind its own 22R: two drivers would meet through at least 44 ohm.
- That the FPGA is the *only* driver is a fact of the drawing only for the stock signal flow. In
  the M3 state it holds **on three conditions** (all in 2.6): **DRESD held low** by the CPU (IC202
  in reset, DAI_P14 high-impedance [D: ADSP-21478 Rev. E Table 11, "DAI_P20-1: I/O/T (ipu), State
  During/After Reset: High-Z"; the internal pull-up is 26 .. 63 k]; note R325 47k pulls DRESD up, `p81 880 465 270 100`: a
  floating P7_5 would release the SHARC), **DRESDD held low** (IC602 in reset: "All pins are in Hi-Z state when RESET is applied",
  McBSP_FSX / FSR are in that group [D: TMS320C5517 SPRS727C 5.7.3.2]),
  and **P2_9 kept a port input** (never SSIWS0 master, never a port output). The two AK4951 are
  not held in reset by the CPU (their PDN pins come from IC202, audit 3.1); they can drive LRCK
  only in master mode, which only IC202 could program over I2C, and IC202 is in reset; their
  power-up default is slave [R: the AK4951 data sheet is not in the repository]. That the SHARC and DV-DSP programs never make these pins outputs
  in normal operation is a firmware fact (all eight SPORTs are clock / frame slaves, SPEC 4.2),
  not a drawing fact.
- The alternative named in the brief, **DATA0 / RBT_DI, is rejected**:
  - DATA0 (H2) is a user I/O after configuration on this family if the bitstream says so (Quartus
    option "Data[0]": use as regular I/O) [Q: the option exists and the full design's .qsf sets it],
    so it *could* be driven. Ball A11 sits on the same net.
  - But the net has three other drivers: the flash IC553 SO whenever its CE# is low (inferred:
    IC553 pins 1 and 2 are drawn as unnamed stubs, `p83 780 630 180 125`), the **CPU
    itself** (P4_3 is an output while `df_fpga_config_ram()` bit-bangs the bitstream, and the
    probe keeps clocking after CONF_DONE), and it is the FPGA's own configuration data input. None
    of them has a series resistor (R584 is a 100k pull-up) [C].
  - If the flash were selected by mistake while the FPGA drove the opposite level, two 3.3 V CMOS
    outputs would fight through no resistance: tens of mA until one of them is released. Not
    instantly destructive, but outside every rating, and it can corrupt a flash read.
  - So in this bitstream H2 and A11 are inputs (H2: option "As input tri-stated" [Q]).
- No other FPGA-to-CPU line qualifies: BCLK (B3 -> P2_8) is the same kind of net and stays in
  reserve; HSK0 is an FPGA *input* shared with the SHARC; nSTATUS / CONF_DONE are configuration
  pins; SCEN has no known ball.
- The CPU has to bit-bang this SPI (RSPI3 cannot read P2_9). The protocol is static: any speed
  below the limit works, there is no timing between frames.
- Confidence: high for the wiring ([C] on both ends of all four nets). The levels fit on paper:
  the FPGA's 3.3-V LVCMOS output gives VCCIO - 0.2 V / 0.2 V at 2 mA (DS Table 14) against the
  CPU's Schmitt input P2_9 with VT+ = 0.66 x PVCC and VT- = 0.8 V (RZ/A1H data sheet Table 3.2)
  [D]. Not yet tried on the board [A].

## 2. Safety

### 2.1 Rules

1. **Hidden balls (27): inputs, no pull-up, no bus hold.** IO standard by bank voltage [C]: 1.8 V
   on banks 2/3 (14 balls, N1 among them: `p83 590 195 80 70`), 3.3-V LVCMOS on banks 4/5 (13).
2. **Named nets on which the FPGA is an input or bidirectional (20): inputs, no pull-up.** Somebody
   else drives them or may drive them.
3. **Named nets whose only driver is the FPGA in the stock design (14): never driven.**
   - **8 without a board pull-down: inputs with the weak pull-up** (R_PU 7 / 25 / 41 k min / typ /
     max at VCCIO 3.3 V [D: DS Table 11]). It keeps the net at the level it has during Icom's own
     configuration, instead of letting the inputs behind it float.
   - **6 with a resistance to ground on the board: plain inputs, no pull-up.** DCCLK1_P,
     DCCLK1_N, DCCLK2_P, DCCLK2_N, NASBS: 100k pull-downs. **AMS** (since revision 3): the 20k of
     the two built-in resistors of Q1056. The board holds a solid low. Table and reasons: 2.3.
4. **FRM (1): the only output.** Tri-stated (weak pull-up) except inside a read frame that began
   with the magic byte, and never while DSPCS is high (section 5).
5. **Every ball the board does not use (71 I/O balls): input tri-stated** (Quartus "Reserve all
   unused pins: As input tri-stated"), not the full design's "with weak pull-up".
6. Configuration scheme **passive serial** in the bitstream, so that DCLK is an input after
   configuration; DATA0, DATA1/ASDO, FLASH_nCE inputs; INIT_DONE, DEV_OE, CRC error off.

Driven balls: **1 of 62** (FRM, only during read frames). Inputs: 61 (27 hidden + 34 named), 8 of
them with the weak pull-up.

### 2.2 Why no pull on the hidden balls, and a pull-up on the stock outputs

Cyclone 10 LP behaviour [D, corrected 2026-12-07 from the handbook]:

- From the end of the power-on reset until the end of configuration, and whenever nCONFIG is
  low, **every user I/O and dual-purpose I/O is tri-stated with its weak pull-up on** (HB
  6.3.2.2: "The user I/O pins and dual-purpose I/O pins have weak pull-up resistors, which are
  always enabled (after POR) before and during configuration"; HB 6.3.2 for nCONFIG low). In
  user mode "the user I/O pins no longer have weak pull-up resistors and function as assigned in
  your design" (HB 6.1.2.1).
- **Not before POR ends**: "The weak pull-up resistors are not enabled prior to POR" (HB 9.2.2).
  For the first 3 .. 9 ms of every power-on (fast POR, DS Table 3 note 5) the pins are plain
  high-impedance.
- **Not on dedicated clock inputs**: the device "supports programmable weak pull-up resistors
  only on user I/O pins but not on dedicated configuration pins, dedicated clock pins, or JTAG
  pins" (HB 5.6.3). **T8 (DIFFCLK_6n) and T9 (DIFFCLK_7n) have no weak pull-up at any time**:
  not during configuration, and none can be switched on in any bitstream. The earlier text
  ("every user I/O") was too wide for these two of the 27 hidden balls.

Consequences:

- "Tri-state with weak pull-up" is a state the board is in at every power-on (hundreds of ms)
  and for as long as a probe holds nCONFIG low (`fpga_cfg` step 1: seconds). It is what the board
  was designed to survive [C by design: the stock sequence passes through it].
- For the **stock outputs without a board pull-down** (rule 3, 8 nets) that state is kept: same
  level as during configuration, no driver, a pull-up that can source at most 0.5 mA into a hard
  low. (The earlier text said this pull-up "cannot fight anything" on all 14 nets. That was wrong
  for six of them: on the DCCLK nets and NASBS it works against 100k / 50k to ground, on AMS
  against the 20k inside Q1056, and makes a divider level. Those six are plain inputs now, 2.3.)
- For the **hidden balls** the pull-up is switched off, for two reasons:
  1. Measurement: a level read on an undriven ball should be the board's level, not ours.
  2. The AD9266 has internal pulls on its mode pins: 30 k down on SCLK/DFS and SDIO/PDWN, 30 k
     up on CSB [D: AD9266 Rev. B Table 8; Table 3 gives 26 k for CSB]. With CSB high the chip is
     in pin mode and **SDIO/PDWN high = power-down** (Table 14). If the FPGA normally drives
     these pins (the guess), a 1.8 V weak pull-up (10 / 57 / 108 k [D: DS Table 11]) against a
     30 k pull-down puts the pin at 0.4 .. 1.35 V around its thresholds (0.8 V / 1.2 V): the ADC
     might be powered down or not. With no pull the ADC's own resistors decide: pin mode, offset
     binary, running (Table 14 defaults). That is the state in which the DCO and the data pins
     toggle, which is what M2 wants to see.
- Floating inputs of the FPGA itself (the 12 DAC balls, nothing drives them while the FPGA does
  not) may sit at mid level and chatter: a little input-buffer current, no damage, and the counters
  will show noise there (the AD9706 has no pull on its data inputs: input current within
  +-10 µA [D: AD9704/05/06/07 Rev. F Table 3]). What an ordinary input does between VIL 0.8 V
  and VIH 1.7 V is not specified, and user inputs have no Schmitt trigger (DS Tables 13, 14)
  [D]. A second bitstream variant with pull-ups on the balls found undriven can tell "undriven"
  from "driven static" later; **it cannot include T8 or T9** (no pull-up exists on a clock ball).
- 3.3 V inputs keep Quartus' default PCI clamp diode to VCCIO (also the hidden balls of banks 4/5)
  [Q]: passive, it only conducts above 3.3 V. The handbook requires it for 3.3-V LVCMOS inputs
  (HB 5.6.7); its current limit is 10 mA (DS Table 3) [D].

### 2.3 The 14 stock-output nets: board pulls, pin mode, expected level

Corrected 2026-12-07, twice. First (schematic audit): the earlier version said the DC-DC sync
inputs would float without the FPGA and therefore needed the weak pull-up, and that DCCLK2_P /
DCCLK2_N feed IC501 / IC502; both were wrong against the drawing. Second (data-sheet check):
AMS was described as going to "the input" of Q1056 with that part's "common terminal on
ground"; that was the wrong way round, and AMS became the sixth plain input.

- **Every sync input has its own 100k pull-down** [C]: DCCLK1_P: R7 (`p80 50 140 330 150`);
  DCCLK1_N: R2 (same crop); DCCLK2_P: R45 at IC41 (`p80 780 150 330 130`) and R203 at IC201
  (`p81 50 110 400 110`); DCCLK2_N: R504 at IC501 (`p83 60 100 320 130`) and R507 at IC502
  (`p83 100 460 300 210`). NASBS has R1086 100k to ground at the gate of Q1051
  (`p86 900 300 230 300`). None of these nets floats when the FPGA pin is high-impedance.
- **Destinations** [C, same crops; re-read 2026-12-07 on `p80 40 130 350 380 300` and the crops
  of DATASHEET_CHECK 7.1]: DCCLK1_P -> R5 0R -> pin 4 SYNC of IC2 **and IC3** (both ADP2370ACPZ,
  FSEL through 10k to VIN); DCCLK1_N -> R1 0R -> pin 5 SYNC of IC1 TPS62110RSAR; DCCLK2_P ->
  pin 8 MODE/SYNC of IC41 (p.80) and IC201 (1R2V of the IF-DSP, p.81), both TPS62300DRC;
  DCCLK2_N -> pin 8 MODE/SYNC of IC501 (1R8V) and IC502 (FPGA1R0V), both TPS62300DRC, and does
  not leave p.83.
- **AMS** [C, `p86 860 290 300 320`, symbol enlarged on `p86 890 530 150 90 1200`]: the net ends
  on two parts and has no discrete resistor.
  - **Q1054** (RUM002N02, N-channel): gate on AMS, source on ground, drain through R1058 1.8k to
    the node R1055 470k / R1057 47k / C1057 at pin 2 of IC1051. Gate threshold 0.3 .. 1.0 V [D:
    RUM002N02 p.2].
  - **Q1056** (LDTA114EE, drawn as a triangle with the transistor inside). The base bar's lead
    leaves through the flat side to ground; the lead with the emitter arrow (pointing at the
    base: PNP) leaves through the right side to AMS; the third terminal, at the apex, goes
    through R1068 2.7k to the base of Q1055 (KTC2875, emitter on ground, collector on C1059
    1 µF, which R1060 0R ties to the node between D1052 and R1061). So Q1056 is a **high-side
    switch: emitter = AMS, base to ground through its built-in R1, collector feeding Q1055's
    base**. The part has R1 = 10 k in series with the base and R2 = 10 k from base to emitter
    [D: LDTA114EE sheet p.2, a mirror copy of the LRC document]: **20 k (14 .. 26 k) from AMS to
    ground at all times**, and the transistor conducts once AMS is above about 1.2 V.
  - AMS high (stock, 3.3 V): Q1054 on, Q1056 and Q1055 on; the pin sources about 1.2 mA. AMS
    low: all three off.

What each net does with the FPGA pin as a plain input and with the weak pull-up. "With weak
pull-up" is also the state during Icom's own configuration: from the end of POR every user and
dual-purpose I/O is tri-stated with its pull-up on [D: HB 6.3.2.2]; all 14 balls are ordinary or
dual-purpose I/O, none is a clock ball.
Divider levels: VCCIO (3.3 V +-5 %) x R_board / (R_board + R_PU) with R_PU = 7 / 25 / 41 k [D: DS
Table 11]; R_PU is not a linear resistor, the levels are estimates.
Generated by `model/gen_m2.py --stock` from `model/m2_map.py` (`STOCK_OUT`).

| Net | Ball | ch | Board pull as drawn | Seen on (SM page, region) | As plain input | With weak pull-up (= during the stock configuration [D]) | Chosen pin mode | Expected read-back |
|---|---|---|---|---|---|---|---|---|
| DFR_WFM | C2 | 26 | none drawn (R533 22 series, straight to IC202 M11) | `p83 735 150 230 135`, `p81 500 440 200 160` | floats | high | weak pull-up | high |
| DFR_RXIF | D1 | 27 | none drawn (R534 22 series, straight to IC202 N6) | `p83 735 150 230 135`, `p81 500 440 200 160` | floats | high | weak pull-up | high |
| DFR_SCIF | G2 | 28 | none drawn (R535 22 series, straight to IC202 M8) | `p83 735 150 230 135`, `p81 500 440 200 160` | floats | high | weak pull-up | high |
| AMS | C15 | 33 | no discrete resistor drawn; Q1056 (LDTA114EE, PNP with R1 = R2 = 10k [D]): emitter on AMS, base lead on ground, = 20k (14 .. 26k) from AMS to ground; gate of Q1054 | `p86 860 290 300 320`, `p86 890 530 150 90 1200` | low | about 1.1 .. 1.4 V: between the logic levels, Q1056 / Q1055 / Q1054 partly on | **plain input** | low |
| HF_FILS | C16 | 34 | unknown: leaves to MAIN 3/8, not drawn there | `p83 960 150 200 160` | unknown | high unless the hidden block pulls down | weak pull-up | no expectation |
| NASBS | G16 | 35 | R1086 100k to ground (at the gate of Q1051) | `p86 900 300 230 300` | low | 2.2 .. 3.2 V (divider) | **plain input** | low |
| RBT_DI_IF | C9 | 37 | none drawn (R527 22, R236 22 series to IC202 K1) | `p83 960 150 200 160`, `p81 230 620 300 170` | floats | high | weak pull-up | high |
| RBT_DI_DV | A13 | 45 | R657 100k to 3R3V | `p84 800 570 230 110`, `p84 780 300 140 290` | high (R657) | high | weak pull-up | high |
| MCLK | A2 | 48 | none drawn (R537 22; IC202 F1, codecs MCKI R260 / R310, IC602 A8) | `p83 735 465 230 150`, `p81 590 250 180 60`, `p84 230 370 140 60` | floats | high | weak pull-up | high |
| BCLK | B3 | 49 | none drawn (R544 22; IC202 L14 R246, codecs BICK, IC602 R673, CPU P2_8 R703) | `p83 735 465 230 150`, `p81 500 440 200 160`, `p84 420 130 300 190`, `p85 480 205 160 170` | floats | high | weak pull-up | high |
| DCCLK1_P | B6 | 56 | R7 100k to ground (R5 0 series; SYNC of IC2 and IC3) | `p80 50 140 330 150`, `p80 50 250 330 250` | low | 2.2 .. 3.2 V (divider) | **plain input** | low |
| DCCLK1_N | A6 | 57 | R2 100k to ground (R1 0 series; SYNC of IC1) | `p80 50 140 330 150` | low | 2.2 .. 3.2 V (divider) | **plain input** | low |
| DCCLK2_P | F8 | 58 | R45 100k (IC41) and R203 100k (IC201) to ground = 50k | `p80 780 150 330 130`, `p81 50 110 400 110` | low | 1.7 .. 3.0 V (divider) | **plain input** | low |
| DCCLK2_N | E8 | 59 | R504 100k (IC501) and R507 100k (IC502) to ground = 50k | `p83 60 100 320 130`, `p83 100 460 300 210` | low | 1.7 .. 3.0 V (divider) | **plain input** | low |

How the mode was chosen:

- **Rule: reproduce the level of Icom's own configuration phase**, i.e. keep the weak pull-up.
  Applied to the 8 nets with no board pull-down: without the pull-up they would float (DFR_*,
  MCLK, BCLK, RBT_DI_IF: inputs of parts in reset or without a clock), or the result is the same
  either way (RBT_DI_DV: R657 already pulls it to 3R3V), or the board side is unknown and the
  configuration-phase state is the only one known to be survived (HF_FILS).
- **Exception: the six nets with a resistance to ground on the board are plain inputs.** This
  does *not* reproduce the configuration-phase level: with the pull-up these nets sit on a
  divider (2.2 .. 3.2 V on a single 100k, 1.7 .. 3.0 V on two, about 1.1 .. 1.4 V on AMS), which
  is at the corner not a logic level for the FPGA's own input buffer (VIH 1.7 V, VIL 0.8 V, DS
  Table 14). As plain inputs the board holds them at a solid low: the level they have whenever
  the 3.3 V rail of the FPGA is not up yet and during POR (no pull-up before POR ends), i.e. at
  the start of every power-on.
  - **The regulators** [D, DATASHEET_CHECK 2 and 7.2]. Low is a documented static mode of all
    seven: TPS62300 "MODE/SYNC = LOW (GND): [...] PWM at high-load currents and [...] PFM at
    light load currents" (threshold 0.4 V); TPS62110 "SYNC = LOW (GND): Power save mode
    enabled" (0.3 V); ADP2370 "SYNC held low forces automatic PWM/PSM operation" (0.4 V). The
    board's low is 0.02 .. 0.05 V (pull-down x pin leakage). No minimum load and no time limit
    in any of the three sheets.
  - What changes against the stock sequence: during Icom's configuration the regulators see
    the divider level, a logic high for the TI parts (thresholds 1.3 V / 1.5 V; margin only
    0.14 V on DCCLK1_N at the worst corner because of the TPS62110's 20 µA pin current) =
    forced PWM; after it they see the FPGA's sync clock. In M3 they see low for the whole
    session (up to 60 s per run).
  - **IC502, the 1.0 V core converter, therefore runs in power-save mode for the whole M3
    session** (as does IC501, 1.8 V): its MODE/SYNC input is low, the M2 design draws little,
    and TI's equation puts the PFM / PWM boundary near 60 mA at 1.0 V. In that mode "the
    converter only operates when the output voltage trips below a set threshold voltage
    (-1.5% VO(NOMINAL))" with a typical ripple of 0.025 x VO p-p (TPS62300 p.16, p.5). The core
    rail's window is 0.97 .. 1.03 V (DS Table 3): -1.5 % and 25 mV p-p stay inside it, but only
    typical values are given. If the rail sagged below the POR trip point the FPGA would reset
    itself (HB 9.4), which shows as CONF_DONE low / LED DS521 lit: an abort criterion
    (STATUS.md). FPGA1R0V on an oscilloscope once during step 3 is a recommended observation.
  - Not chosen: driving the sync inputs high or with a clock. It would add driven balls to a
    listen-only bitstream.
- **AMS**: until revision 2 it kept the weak pull-up "because the load is known only from memory
  of the part". The part's sheet is now read and the symbol settled (above): the pull-up cannot
  hold this net high, it parks it at about 1.1 .. 1.4 V, with Q1054, Q1056 and Q1055 half on
  and the FPGA's own input in its undefined band. As a plain input the 20 k gives a solid low
  (at most 0.26 V with 10 µA of pin leakage): all three transistors off, a defined read-back,
  no current from the FPGA. Neither state can key the transmitter (the circuit is on the
  detector / APC side, TXS is not involved). **Expected read-back low; a high is a review item,
  not an abort**, because the resistor values come from a data sheet and the drawing shows
  none.
- **HF_FILS**: the far end is not drawn (hidden block). Weak pull-up, no expectation.

Read-back in M3 (channels in the table; `model/m2_analyze.py: check_expected_levels()`,
`split_level_deviations()`): **DCCLK1_P, DCCLK1_N, DCCLK2_P, DCCLK2_N and NASBS must read low in
every LEVEL poll and count no edges; AMS should read low; DFR_WFM, DFR_RXIF, DFR_SCIF, RBT_DI_IF,
RBT_DI_DV, MCLK, BCLK should read high.** A DCCLK or NASBS channel reading high or toggling
means something drives a net that the drawing says only the FPGA drives: abort criterion
(STATUS.md). AMS reading high, or a pulled-up net reading low (a load stronger than R_PU that
the drawing does not show): finish the read-out, do not repeat before it is understood.

### 2.4 Everything else that stays undriven

- **MCLK, BCLK, DFR_RXIF / SCIF / WFM, RBT_DI_IF, RBT_DI_DV**: loads are the IF-DSP, the DV-DSP,
  the codecs and the CPU. Both DSPs are in reset (DRESD, DRESDD low), so they need no clock; the
  codecs are only ever programmed by the IF-DSP [C, RX_CONTROL] (they are not held in reset by
  the CPU: their PDN pins come from IC202, audit 3.1). Without MCLK the DSPs cannot run:
  **this bitstream cannot boot them, and must not be asked to.**
- **Flash routing (RBT_CS / CK / DO / DI, RBT_*_IF, RBT_*_DV)**: all inputs. The FPGA never selects
  or clocks IC553; R586 keeps CE# high when the CPU releases it.
- **HF_FILS** (meaning guessed): weak pull-up = its level during configuration.
  **NASBS**: plain input, low on R1086 (Q1051 off). **AMS**: plain input, low on the 20 k inside
  Q1056 (Q1054, Q1056, Q1055 off); AMS is the emitter of Q1056 and the gate of Q1054 [C
  `p86 860 290 300 320`, `p86 890 530 150 90 1200`; D for the resistors]. None of them can key
  anything without TXS. Details in 2.3.
- **INIT_DONE** is G16 = NASBS: the option is off, G16 is a plain input [Q].
- **nCEO** (F16, not connected): "use as regular I/O" and unused, so input tri-stated [Q], not the
  default output.

### 2.5 Every ball the board uses

`ch` = channel number in the read-out. Generated by `model/gen_m2.py --table` from
`model/m2_map.py`, the same table the top level, the .qsf and the pin check are made from.

| Ball | Bank | Net / port | ch | Direction in M2 | Level | IO standard | Stock role | Why safe |
|---|---|---|---|---|---|---|---|---|
| J2 | 2 | HB_J2 | 0 | input, no pull | Hi-Z | 1.8 V | hidden stub | net unknown: never driven, no pull that could shift a level |
| J1 | 2 | HB_J1 | 1 | input, no pull | Hi-Z | 1.8 V | hidden stub | net unknown: never driven, no pull that could shift a level |
| P2 | 2 | HB_P2 | 2 | input, no pull | Hi-Z | 1.8 V | hidden stub | net unknown: never driven, no pull that could shift a level |
| P1 | 2 | HB_P1 | 3 | input, no pull | Hi-Z | 1.8 V | hidden stub | net unknown: never driven, no pull that could shift a level |
| R3 | 3 | HB_R3 | 4 | input, no pull | Hi-Z | 1.8 V | hidden stub | net unknown: never driven, no pull that could shift a level |
| T3 | 3 | HB_T3 | 5 | input, no pull | Hi-Z | 1.8 V | hidden stub | net unknown: never driven, no pull that could shift a level |
| R5 | 3 | HB_R5 | 6 | input, no pull | Hi-Z | 1.8 V | hidden stub | net unknown: never driven, no pull that could shift a level |
| T5 | 3 | HB_T5 | 7 | input, no pull | Hi-Z | 1.8 V | hidden stub | net unknown: never driven, no pull that could shift a level |
| R6 | 3 | HB_R6 | 8 | input, no pull | Hi-Z | 1.8 V | hidden stub | net unknown: never driven, no pull that could shift a level |
| T6 | 3 | HB_T6 | 9 | input, no pull | Hi-Z | 1.8 V | hidden stub | net unknown: never driven, no pull that could shift a level |
| R7 | 3 | HB_R7 | 10 | input, no pull | Hi-Z | 1.8 V | hidden stub | net unknown: never driven, no pull that could shift a level |
| T7 | 3 | HB_T7 | 11 | input, no pull | Hi-Z | 1.8 V | hidden stub | net unknown: never driven, no pull that could shift a level |
| T8 | 3 | HB_T8 | 12 | input, no pull | Hi-Z | 1.8 V | hidden stub | net unknown: never driven, no pull that could shift a level |
| R11 | 4 | HB_R11 | 13 | input, no pull | Hi-Z | 3.3-V LVCMOS | hidden stub | net unknown: never driven, no pull that could shift a level |
| T11 | 4 | HB_T11 | 14 | input, no pull | Hi-Z | 3.3-V LVCMOS | hidden stub | net unknown: never driven, no pull that could shift a level |
| R12 | 4 | HB_R12 | 15 | input, no pull | Hi-Z | 3.3-V LVCMOS | hidden stub | net unknown: never driven, no pull that could shift a level |
| T12 | 4 | HB_T12 | 16 | input, no pull | Hi-Z | 3.3-V LVCMOS | hidden stub | net unknown: never driven, no pull that could shift a level |
| R13 | 4 | HB_R13 | 17 | input, no pull | Hi-Z | 3.3-V LVCMOS | hidden stub | net unknown: never driven, no pull that could shift a level |
| T13 | 4 | HB_T13 | 18 | input, no pull | Hi-Z | 3.3-V LVCMOS | hidden stub | net unknown: never driven, no pull that could shift a level |
| T14 | 4 | HB_T14 | 19 | input, no pull | Hi-Z | 3.3-V LVCMOS | hidden stub | net unknown: never driven, no pull that could shift a level |
| T15 | 4 | HB_T15 | 20 | input, no pull | Hi-Z | 3.3-V LVCMOS | hidden stub | net unknown: never driven, no pull that could shift a level |
| T9 | 4 | HB_T9 | 21 | input, no pull | Hi-Z | 3.3-V LVCMOS | hidden stub | net unknown: never driven, no pull that could shift a level |
| N15 | 5 | HB_N15 | 22 | input, no pull | Hi-Z | 3.3-V LVCMOS | hidden stub | net unknown: never driven, no pull that could shift a level |
| N16 | 5 | HB_N16 | 23 | input, no pull | Hi-Z | 3.3-V LVCMOS | hidden stub | net unknown: never driven, no pull that could shift a level |
| R16 | 5 | HB_R16 | 24 | input, no pull | Hi-Z | 3.3-V LVCMOS | hidden stub | net unknown: never driven, no pull that could shift a level |
| P16 | 5 | HB_P16 | 25 | input, no pull | Hi-Z | 3.3-V LVCMOS | hidden stub | net unknown: never driven, no pull that could shift a level |
| C2 | 1 | DFR_WFM | 26 | input, weak pull-up | weak high (R_PU) | 3.3-V LVCMOS | IC202 DAI_P06 (IF-DSP in reset) | stock FPGA is the driver; not driven here, the pull-up holds the configuration-phase level |
| D1 | 1 | DFR_RXIF | 27 | input, weak pull-up | weak high (R_PU) | 3.3-V LVCMOS | IC202 DAI_P01 (IF-DSP in reset) | stock FPGA is the driver; not driven here, the pull-up holds the configuration-phase level |
| G2 | 1 | DFR_SCIF | 28 | input, weak pull-up | weak high (R_PU) | 3.3-V LVCMOS | IC202 DAI_P07 (IF-DSP in reset) | stock FPGA is the driver; not driven here, the pull-up holds the configuration-phase level |
| G1 | 1 | DFX_TXIF | 29 | input, no pull | Hi-Z | 3.3-V LVCMOS | IC202 DAI_P03 drives it in operation | another device drives or may drive this net |
| K15 | 5 | FP_STB | 30 | input, no pull | Hi-Z | 3.3-V LVCMOS | sub CPU PA10 | another device drives or may drive this net |
| K16 | 5 | FP_CLK | 31 | input, no pull | Hi-Z | 3.3-V LVCMOS | sub CPU PA8 | another device drives or may drive this net |
| L16 | 5 | FP_TXD | 32 | input, no pull | Hi-Z | 3.3-V LVCMOS | sub CPU PA9 | another device drives or may drive this net |
| C15 | 6 | AMS | 33 | input, no pull (board pull-down) | low (board) | 3.3-V LVCMOS | Q1056 emitter (LDTA114EE: R2 + R1 = 20k to ground) and Q1054 gate (APC loop); meaning guessed | stock FPGA is the driver; not driven here, the board pull-down holds a solid low |
| C16 | 6 | HF_FILS | 34 | input, weak pull-up | R_PU against an unknown board side: no expectation | 3.3-V LVCMOS | into the RX ADC block; meaning guessed | stock FPGA is the driver; not driven here, the pull-up holds the configuration-phase level |
| G16 | 6 | NASBS | 35 | input, no pull (board pull-down) | low (board) | 3.3-V LVCMOS | Q1051 gate, R1086 100k to ground; meaning guessed; INIT_DONE option OFF | stock FPGA is the driver; not driven here, the board pull-down holds a solid low |
| D9 | 7 | RBT_DO_IF | 36 | input, no pull | Hi-Z | 3.3-V LVCMOS | IC202 DPI (bidirectional net) | another device drives or may drive this net |
| C9 | 7 | RBT_DI_IF | 37 | input, weak pull-up | weak high (R_PU) | 3.3-V LVCMOS | IC202 K1 DPI_P02 (IF-DSP in reset) | stock FPGA is the driver; not driven here, the pull-up holds the configuration-phase level |
| B10 | 7 | RBT_CS | 38 | input, no pull | Hi-Z | 3.3-V LVCMOS | IC553 CE#, CPU P4_1, R586 100k pull-up | another device drives or may drive this net |
| A10 | 7 | RBT_CK | 39 | input, no pull | Hi-Z | 3.3-V LVCMOS | IC553 SCK, CPU P4_0, DCLK, R585 100k | another device drives or may drive this net |
| B11 | 7 | RBT_DO | 40 | input, no pull | Hi-Z | 3.3-V LVCMOS | IC553 SI, CPU P4_2, R583 100k | another device drives or may drive this net |
| A11 | 7 | RBT_DI | 41 | input, no pull | Hi-Z | 3.3-V LVCMOS | IC553 SO, CPU P4_3, DATA0, R584 100k | another device drives or may drive this net |
| B12 | 7 | RBT_CS_DV | 42 | input, no pull | Hi-Z | 3.3-V LVCMOS | IC602 (DV-DSP in reset) | another device drives or may drive this net |
| A12 | 7 | RBT_CK_DV | 43 | input, no pull | Hi-Z | 3.3-V LVCMOS | IC602 | another device drives or may drive this net |
| B13 | 7 | RBT_DO_DV | 44 | input, no pull | Hi-Z | 3.3-V LVCMOS | IC602 | another device drives or may drive this net |
| A13 | 7 | RBT_DI_DV | 45 | input, weak pull-up | weak high (R_PU) | 3.3-V LVCMOS | IC602 P6 (DV-DSP in reset), R657 100k to 3R3V | stock FPGA is the driver; not driven here, the pull-up holds the configuration-phase level |
| D14 | 7 | HSK0 | 46 | input, no pull | Hi-Z | 3.3-V LVCMOS | IC202 HSK0, CPU P7_6, R331 220k pull-up | another device drives or may drive this net |
| C14 | 7 | SCS_ADC | 47 | input, no pull | Hi-Z | 3.3-V LVCMOS | IC202 flag (ADC chip select) | another device drives or may drive this net |
| A2 | 8 | MCLK | 48 | input, weak pull-up | weak high (R_PU) | 3.3-V LVCMOS | IC202 CLKIN, codecs MCKI, IC602 (all without clock: both DSPs in reset) | stock FPGA is the driver; not driven here, the pull-up holds the configuration-phase level |
| B3 | 8 | BCLK | 49 | input, weak pull-up | weak high (R_PU) | 3.3-V LVCMOS | IC202 DAI_P04, codecs BICK, IC602, CPU P2_8 | stock FPGA is the driver; not driven here, the pull-up holds the configuration-phase level |
| B4 | 8 | RBT_CK_IF | 50 | input, no pull | Hi-Z | 3.3-V LVCMOS | IC202 DPI (bidirectional net) | another device drives or may drive this net |
| B7 | 8 | RBT_CS_IF | 51 | input, no pull | Hi-Z | 3.3-V LVCMOS | IC202 DPI (bidirectional net) | another device drives or may drive this net |
| A4 | 8 | DSPCS | 52 | input, no pull | Hi-Z | 3.3-V LVCMOS | CPU RSPI3 SSL (P3_1): read-out chip select | another device drives or may drive this net |
| B5 | 8 | DSPR | 53 | input, no pull | Hi-Z | 3.3-V LVCMOS | CPU RSPI3 MOSI (P3_2): read-out data in | another device drives or may drive this net |
| A5 | 8 | DSPCK | 54 | input, no pull | Hi-Z | 3.3-V LVCMOS | CPU RSPI3 RSPCK (P3_0): read-out clock | another device drives or may drive this net |
| A7 | 8 | PSVS | 55 | input, no pull | Hi-Z | 3.3-V LVCMOS | CPU P7_3 | another device drives or may drive this net |
| B6 | 8 | DCCLK1_P | 56 | input, no pull (board pull-down) | low (board) | 3.3-V LVCMOS | IC2 and IC3 ADP2370 SYNC (pin 4), R7 100k to ground | stock FPGA is the driver; not driven here, the board pull-down holds a solid low |
| A6 | 8 | DCCLK1_N | 57 | input, no pull (board pull-down) | low (board) | 3.3-V LVCMOS | IC1 TPS62110 SYNC (pin 5), R2 100k to ground | stock FPGA is the driver; not driven here, the board pull-down holds a solid low |
| F8 | 8 | DCCLK2_P | 58 | input, no pull (board pull-down) | low (board) | 3.3-V LVCMOS | IC41 and IC201 TPS62300 MODE/SYNC, R45 and R203 100k to ground | stock FPGA is the driver; not driven here, the board pull-down holds a solid low |
| E8 | 8 | DCCLK2_N | 59 | input, no pull (board pull-down) | low (board) | 3.3-V LVCMOS | IC501 (1R8V) and IC502 (FPGA1R0V) TPS62300 MODE/SYNC, R504 and R507 100k to ground | stock FPGA is the driver; not driven here, the board pull-down holds a solid low |
| N1 | 2 | HB_N1 | 60 | input, no pull | Hi-Z | 1.8 V | hidden stub | net unknown: never driven, no pull that could shift a level |
| A3 | 8 | FRM | - | OUTPUT, tri-state + weak pull-up outside a read frame | 0/1 in a read frame, else weak high | 3.3-V LVCMOS | CPU P2_9 (read-out data out); also IC202 DAI_P14, codecs LRCK, IC602 FSX/FSR | FPGA-sourced net by the port arrows of all four sheets; the other five pins on it are inputs while DRESD / DRESDD are low and P2_9 is a port input (2.6) |

Configuration and dedicated pins (not user I/O; state in this bitstream [Q]):

| Ball | Pin | Net | In M2 |
|---|---|---|---|
| H2 | DATA0 | RBT_DI | input (option "As input tri-stated") |
| H1 | DCLK | RBT_CK | input (passive serial). **With Quartus' default scheme (active serial) the fitter makes it "As output driving ground"**: the full design's .qsf had that default until 2026-12-07; it now states passive serial and its build checks H1 too (STATUS.md) |
| C1, D2 | DATA1/ASDO, FLASH_nCE | not connected | inputs |
| F4, H14 | nSTATUS, CONF_DONE | RBT_ST, RBT_BT | open-drain configuration pins, released in user mode |
| H5, J3 | nCONFIG, nCE | RBT_CFG, GND | inputs |
| J4 | TDO | FPTDO (IC551/552) | JTAG output, active only in a JTAG shift |
| 14 dedicated clock inputs not used (reported "GND+") | | not connected | input-only pins |

### 2.6 What the main CPU must hold while this bitstream is loaded

The pin set of `main/probes/common/rails.c` / `df_rails_on()` (= stock `FUN_2011c458(0)`,
DSP_FPGA_BOOT 4), unchanged, plus the read-out pins:

| Pin | State | Why |
|---|---|---|
| PWRS P7_15 | high | the FPGA, IC553 and the ADC have no supply without it |
| **SCTXS P4_9** | **low**, read back on the pin before PWRS rises | no transmit request to the sub-CPU |
| sub-CPU link (SCIF3, SCTRG) | untouched | TXS / VTXS / UTXS are sub-CPU outputs; nothing is sent to it |
| RESL P10_6 | low | bias DACs and RF/PA shift registers in reset |
| DMSTB P6_3, DPSTB P6_6 | inputs | no DAC strobe possible |
| MDAT, MCK, RFSTB, PASTB | low | serial bus defined |
| **DRESD P7_5** | **driven low** for the whole time (never an input: R325 47k pulls the net up, `p81 880 465 270 100`) | IF-DSP in reset: it does not drive its flags (SCS_ADC, HSK0, DFX_TXIF), **cannot make DAI_P14 = FRM an output**, cannot program the codecs as LRCK masters, and does not listen on DSPCK / DSPR |
| **DRESDD P4_8** | **output low** | DV-DSP in reset: **FSX (on FRM) stays an input** |
| DSP_PD P7_14 | low | stock level |
| RBT_CFG P2_2 | low -> high only for the configuration; low again at the end | nCONFIG; low returns every user and dual-purpose ball to tri-state + pull-up at once (HB 6.3.2 [D]; the clock balls T8 / T9 to plain high-impedance) |
| RBT_CK / CS / DO / DI P4_0..3 | inputs after configuration | the flash stays deselected (R586), nobody drives DATA0 |
| DSPCK P3_0, DSPR P3_2 | port outputs, idle low | read-out |
| DSPCS P3_1 | port output, idle high | read-out |
| DSPX P3_3 | input | not used |
| **FRM P2_9**, BCLK P2_8 | **port inputs**, never SSIF outputs, never port outputs | P2_9 is the read-out data line; with DRESD and DRESDD low this is the third condition for the FPGA being the only driver of FRM (1.2) |
| PSVS P7_3 | high | stock level |
| watchdog | running | as for every step with PWRS on |

Not allowed while it is loaded: releasing either DSP reset; any RSPI3 word of the stock protocol
(`02 ..` boot select and the rest: harmless to this design, which ignores every frame that does
not start with 0xA7, but they belong to a state this bitstream cannot support); any sub-CPU frame;
SCTXS high; RESL high. Dummy load on the antenna socket, as for `dsp_boot`.

End of the session: RBT_CFG low, rails off. Configuration is volatile: a power cycle loads Icom's
bitstream from IC553. Nothing is written to any flash.

### 2.7 Loading it: configuration timing for the M3 probe

All [D]: DS Table 40 (passive serial, the column for the 1.0 V core), DS Table 39 / 3, HB
6.1.2.1, 6.2.1, 6.3.2, PCG. The probe has to keep every line; the stock loader's own timing is
not a reference for a bit-banged load from RAM.

| Step | Requirement | Source |
|---|---|---|
| Before releasing nCONFIG | nCONFIG low until 3R3V, FPGA1R0V, FPGA2R5V **and 1R8V** are stable and POR is over: at least 10 ms after PWRS. (Fast POR is 3 .. 9 ms and each supply must be in range within 3 ms; MSEL2 is tied to 1R8V, a rail the POR circuit does not watch: it monitors VCCINT, VCCA and VCCIO of banks 1, 5, 6, 8.) R582 100k holds nCONFIG low while the CPU pin is an input | DS Table 3 note 5, HB 6.2.1, HB 9.4 |
| nCONFIG low pulse | at least 500 ns (tCFG) | DS Table 40 |
| nCONFIG low -> nSTATUS low, CONF_DONE low | within 500 ns each (tCF2ST0, tCF2CD): after the pulse both must read low | DS Table 40 |
| nCONFIG high -> nSTATUS high | at most 230 µs (tCF2ST1). **Not high 1 ms after nCONFIG was released: abort, no DCLK edge** | DS Table 40 |
| First rising DCLK edge | at least 230 µs after nCONFIG high (tCF2CK) and at least 2 µs after nSTATUS high (tST2CK) | DS Table 40 |
| DCLK | at most **66 MHz** on this 1.0 V device (133 MHz is the 1.2 V figure); high and low time at least 6.4 ns each; it may be stopped at any time ("no maximum DCLK period") | DS Tables 39 / 40, HB 6.1.2.1 |
| DATA0 | set up 8 ns before the rising DCLK edge, hold 0 ns; the **LSB of each .rbf byte first** | DS Table 40, HB 6.1.2.1 |
| nSTATUS during the data | low = error; the FPGA may restart by itself and release nSTATUS again after as little as 45 µs (tSTATUS 45 .. 230 µs): a poll can miss it | HB 6.3.2.4, DS Table 40 |
| End of the data | **all bytes sent and CONF_DONE still low: abort** ("If all configuration data is sent, but CONF_DONE or INIT_DONE has not gone high, the external device must reconfigure the target device"). Read nSTATUS once more after the last byte | HB 6.1.2.1 |
| After CONF_DONE goes high | **two more falling DCLK edges** are required to start the initialisation; then wait: CONF_DONE high to user mode is 300 .. 650 µs (tCD2UM, on the internal oscillator). The probe waits **2 ms** before the first read-out frame | HB 6.1.2.1, DS Table 40 |
| INIT_DONE | cannot be watched: the option is off and G16 is NASBS, held low by R1086. Hence the fixed wait | PCG, 2.4 |
| DCLK, DATA0 afterwards | must not float: R585 / R584 100k to 3R3V hold them when the CPU releases P4_0 / P4_3 | HB 6.1.2.1, PCG |
| Restart after an error | only with nCONFIG low for at least 500 ns | DS Table 40 |
| File | the compressed .rbf (`ON_CHIP_BITSTREAM_DECOMPRESSION ON`): passive serial accepts both forms (HB 6.4; only JTAG excludes compression); compressed is what the flash path needs later (uncompressed 10CL025 = 5 748 552 bits = 718 569 bytes, HB Table 42, more than the 524 280 bytes Icom's loader streams) | HB 6.4, Table 42 |

Scheme: MSEL[2:0] = 100 [C wiring] = passive serial, fast POR, configuration voltage 3.3 / 3.0 /
2.5 V [D: HB Table 44, the table for packages without MSEL[3], U256 named]. The handbook wants
MSEL pins on VCCA or ground (HB 6.3.1); Icom's MSEL2 is on **1R8V** (`p83 540 590 220 180`). The
MSEL inputs are powered from VCCINT (HB Table 45) and have 9 k to ground (PCG), so 1.8 V reads as
high once IC501 is up; the stock radio configures this way. It is the reason for the 10 ms wait.

## 3. Channels

64 channels. 0..25 hidden balls, 26..59 named balls (table above), **60 hidden ball N1** (bank 2,
1.8 V; added 2026-12-07, the numbers of the other channels did not change), **61 internal
oscillator**, **62 / 63 pair sampler** (channel A latched at the rising / falling
edge of channel B, section 4.4).

| ch | ball | | ch | ball | | ch | ball | | ch | ball |
|---|---|---|---|---|---|---|---|---|---|---|
| 0 | J2 | | 7 | T5 | | 13 | R11 | | 20 | T15 |
| 1 | J1 | | 8 | R6 | | 14 | T11 | | 21 | T9 |
| 2 | P2 | | 9 | T6 | | 15 | R12 | | 22 | N15 |
| 3 | P1 | | 10 | R7 | | 16 | T12 | | 23 | N16 |
| 4 | R3 | | 11 | T7 | | 17 | R13 | | 24 | R16 |
| 5 | T3 | | 12 | T8 | | 18 | T13 | | 25 | P16 |
| 6 | R5 | | 60 | **N1** | | 19 | T14 | | | |

## 4. What is measured

### 4.1 Edge counters (all 64 channels, no clock needed)

`CNT[ch]`, 32 bit: rising edges of the channel while the gate was open. The gate bit passes two
flip-flops clocked by the channel itself, so a rising edge counts if the gate was open at the
rising edge before it: the window is shifted by one edge, not shortened.
- A continuous clock is counted exactly (+-1). Two balls with the same frequency give the same
  count +-2.
- Of a burst the first edge is not counted; a single isolated edge is missed. Static lines are
  seen in the LEVEL registers.
- Read only with GATE = 0 (the ripple chain needs about 100 ns to settle; any bit-banged frame is
  slower than that).
- A channel that stopped before the gate closed still has its gate flip-flop set: its next edge
  counts once, even with GATE = 0 or after CLR. One stray count on bursty signals.

### 4.2 Level sampler (no clock needed)

`LEVEL0/1`: the level of all 64 channels, through two flip-flops on DSPCK, held together at the end
of byte 1 of every frame: one joint sample per frame. Polled a few hundred times at irregular
intervals it gives the fraction of time each ball is high and, because the sample is joint, any
pairwise statistic the host wants.

### 4.3 Level time and pair correlator (internal oscillator)

While the gate is open the oscillator samples channel A (`SEL_A`) and channel B (`SEL_B`):
`C_OSC` = samples, `C_A` = samples with A high, `C_B` = with B high, `C_X` = with A != B.
- `C_A / C_OSC` = high time of A (duty cycle); low time = the rest.
- `C_X / C_OSC` for two clocks of the same frequency = their phase difference / 180 degrees
  (magnitude; channels 62 / 63 as levels give the sign).
- `CNT[61] / gate time` = the oscillator's frequency.

### 4.4 Pair sampler (channels 62, 63)

A flip-flop latches channel A at every rising edge of channel B (channel 62) and another at every
falling edge (channel 63); both are counted like any channel. With A = an ADC pin and B = the DCO
these are the two bits that share the pin (the AD9266 puts the odd bit in the first half of the
sample period and the even bit in the second [C, data sheet]), de-interleaved.
- The sampling instant is not calibrated: both signals pass the channel multiplexers (about 12 ns
  each in the slow corner [Q], their difference is what matters and is unknown within a few ns).
  If an edge of B falls on the data transition, the two streams mix and the rates look alike.
  `CTRL` bit 24 (`B_DLY`) sends B through six more logic cells (a few ns) as a second phase; B =
  the clock ball instead of the DCO is a third.

## 5. Read-out protocol

SPI mode 0 (clock idle low, data valid on the rising edge), MSB first. DSPCS low for the whole
frame. Timing analysis allows DSPCK up to 25 MHz (constraint 40 ns; Fmax 38 MHz slow corner [Q]);
the CPU will bit-bang far below that. Minimum DSPCS high time between frames: none beyond one
DSPCK half period.

```
DSPCS  ‾\__________________________________________________________/‾
DSPR     [ A7 ][ W | addr ][ write word(s), 32 bit each, MSB first ]
FRM      -------- Hi-Z ----[ read word(s), 32 bit each, MSB first  ]-- Hi-Z
```

- byte 0: **0xA7**. Any other value: the frame is ignored, FRM stays Hi-Z. (0xA7 is not an opcode
  of the stock RSPI3 words listed in RX_CONTROL 4.)
- byte 1: bit 7 = 1 write, 0 read; bits 6..0 = register address.
- then any number of 32-bit words; the address increments after each word (0x7F wraps to 0x00).
  - write: the word takes effect on its 32nd rising edge.
  - read: FRM is driven from the falling edge of the 16th clock and shows bit 31; it changes on
    falling edges; the CPU samples it before (or on) each rising edge. FRM returns to Hi-Z when
    DSPCS goes high (asynchronously) and is never driven in a write frame.
- An undriven FRM reads high (pull-up): "no answer" is `FFFFFFFF`.

| Addr | Name | Access | Content |
|---|---|---|---|
| 0x00 | ID | r | **0x705D15C1**: proves the link |
| 0x01 | VERSION | r | **0x4D320340**: "M2", revision 0x03, 0x40 channels (0x4D320240 was revision 2, 0x4D320140 revision 1) |
| 0x02 | CTRL | rw | bit 0 GATE (1 = count); bit 1 CLR (clears all counters; only stored if GATE is written 0 in the same word); bits 13..8 SEL_A; bits 21..16 SEL_B; bit 24 B_DLY |
| 0x03 | STATUS | r | bit 0 GATE, bit 1 CLR, bit 2 = the gate as the oscillator domain sees it (follows bit 0 within a few oscillator periods; stuck at 0 = no oscillator) |
| 0x04 | SCRATCH | rw | any value |
| 0x05 | NSCRATCH | r | ~SCRATCH |
| 0x06 | LEVEL0 | r | levels of channels 31..0 (bit = channel) |
| 0x07 | LEVEL1 | r | levels of channels 63..32 (bit = channel - 32) |
| 0x08 | C_OSC | r | oscillator samples in the gate |
| 0x09 | C_A | r | samples with A high |
| 0x0A | C_B | r | samples with B high |
| 0x0B | C_X | r | samples with A != B |
| 0x40 + ch | CNT[ch] | r | rising edges of channel ch in the gate |

One measurement:

```
write CTRL = CLR | SEL            (gate closed, counters cleared)
write CTRL = SEL                  (clear released)
write CTRL = GATE | SEL           t0 = time of the last rising DSPCK edge of this frame
... wait (10 ms .. 1 s) ...
write CTRL = SEL                  t1 likewise; gate time = t1 - t0
read  0x40, 64 words              all counters in one frame
read  0x08, 4 words               correlator
```

Link proof before anything else: read ID; write SCRATCH, read SCRATCH and NSCRATCH. A frame with a
wrong first byte must read `FFFFFFFF`.

## 6. From the numbers to the pin map (`model/m2_analyze.py`)

1. **Clocks.** In one gate the hidden balls with the highest count, equal within +-3, are
   continuous clocks. Expected: two, with count / gate time = 64.512 MHz. The one on a 1.8 V bank
   (2/3) is the **DCO**, the one on a 3.3 V bank (4/5) the **TCXO copy**: the AD9266 output supply
   is 1.8 V [C bank voltage; that IC412's copy is a 3.3 V signal is A]. Without a signal on the ADC
   the pin D15_D14 can look like a third clock (a constant 1,0 pattern): the tone removes one edge
   per tone cycle from it, a clock keeps its count.
2. **Data pins**: the other active hidden balls on the 1.8 V banks (expected 8 of the 14; N1 on
   channel 60 is treated like the other 13). The rest is static; LEVEL polls give their level.
3. **Pin order.** Edge counts of the pins themselves do not order them: a pin carries two bits and
   toggles at up to the sample rate whenever they differ. The de-interleaved streams do: one gate
   per data pin with A = the pin, B = the DCO, read `CNT[62]`, `CNT[63]` and `CNT[DCO]`.
   rho = rising edges / (DCO edges / 4); a random bit has rho = 1. For a slow tone of amplitude A
   (LSB) and frequency f a bit of weight 2^b changes 4 A f / 2^b times per second: **rho halves per
   bit weight** until it saturates. Usable ladder: 16 A f / fs < 2^b < A, i.e. a factor fs / (16 f)
   per signal level (80 at 50 kHz, 0.6 at 7 MHz: **the tone must be at LF**, some tens of kHz).
   Pins below the ladder are ordered from a run with a weaker signal or none (noise alone orders
   bits 4..8).
4. The slower stream of a pin is its odd bit: tells on which DCO edge the odd bit is latched.
5. **Limit**: D3_D2 and D1_D0 are random in every run; only bit 3 is about 1 % slower with 4.6 LSB
   rms noise. That needs a gate of 50 ms or more and a quiet front end; otherwise that pair stays
   "one of two" and is settled by continuity or by the full design's own noise spectrum later.

6. **Stock-output levels** (`check_expected_levels()`): the 13 nets with a known board level
   (2.3) against the LEVEL polls; any deviation is listed by net, and
   `split_level_deviations()` sorts it into "abort" (a DCCLK net or NASBS) and "review" (AMS, a
   pulled-up net).
7. **Order hypotheses** (`SPEC.md` 3, `m2_map.DAC_ORDER` / `ADC_ORDER`):
   - ADC: `adc_hypothesis()` compares the measured pin order with the design's guess (R3..T7 =
     D1_D0..D15_D14) and its reverse, the two orders the layout allows: "design", "reversed",
     "... (lowest two pins not resolved)" or "neither".
   - DAC: **not measurable in a listen-only run.** H-design and H-layout use the same 12 balls
     and differ only in DB8..DB11; nothing drives a DAC input while the FPGA does not.
     `dac_report()` checks the shared premise (none of the 12 balls toggles; a clock or data
     there would break both hypotheses), reports their levels, and returns "undecided" with the
     four bits in question. Settling them needs a continuity measurement or a later bitstream
     that drives the DAC (SPEC 3).

## 7. Verification (2026-12-07)

`sim/rsim.sh sim/run_all.sh` (image `q705fpga-dev:1`, no network), log in `out/fpga/sim/`:

| Test | Checks | Failed |
|---|---|---|
| full design: units 11, DDC 14, chains 15, DUC 7, top 23 | **70** | 0 |
| `test_dcsync.py` (full design's DC-DC sync outputs, new) | **10** | 0 |
| `gen_m2.py --check` (generated top and .qsf match the table) | PASS | |
| `test_disc.py`: M2 top in the board model, 3 scenarios, Icarus Verilog 12 (4-state) | **100** (96 in revision 2, 78 before the audit changes) | 0 |

Revision 3 added 4 checks: per scenario "AMS high is a review item, NASBS high an abort"
(`split_level_deviations`), and one unit check of `level_severity` and the VERSION word; the
map check now expects 8 pulled-up + 6 plain stock outputs, the level check 13 nets, and the
bench ties AMS low as the board would.

Before the audit changes the same run gave 70 + 78, 0 failed. The 18 checks of the audit
(written for revision 2, where the map had 9 pulled-up + 5 plain): 4 unit checks
(map: 27 hidden, N1 = channel 60, 9 pulled-up + 5 plain stock outputs; `adc_hypothesis`,
`dac_report`, `check_expected_levels` on synthetic data); per scenario N1 on channel 60, the
expected levels, a wrong level being reported, the DAC premise; the ADC order hypothesis in A and
B. Written before the map and the generator were changed; the first run failed as intended (no
port `HB_N1` in the top, `gen_m2 --check` FAIL).

Scenarios: A and B scramble the hidden balls (clock copy on a random 3.3 V ball; DCO, 8 data pins,
OR and four undriven balls on random 1.8 V balls, N1 included: in A it carries an ADC data pin, in
B and C it is static; DCO edge 0.3 ns after / before the data
change); C has no clock copy on any ball and a dead internal oscillator. The ADC model is 16-bit
offset binary, interleaved, DC offset 137 LSB, Gaussian noise 4.6 LSB rms, tone 50.4 kHz at 0.9 FS
or none. Gates of 0.5 ms. The test only talks through the SPI read-out.

| What | Result |
|---|---|
| Link | ID 705D15C1, VERSION, scratch and its inverse; write with a wrong magic ignored; reads with magic 5A, A6, 27, 53, FF, 00 not answered; frames of 7 / 15 / 16 bits, 40 clocks with DSPCS high and DSPCS falling while DSPCK is high leave the next frame intact; address wraps 7F -> 00 |
| No X / Z in any read word | 0 flagged |
| N1 (channel 60) | A: an ADC data pin (D13_D12), found and ordered like the others; B, C: static low, count 0 |
| Stock-output levels | DCCLK1_P/N, DCCLK2_P/N, NASBS read low, the 7 pulled-up nets with an expectation read high (the bench ties them as the board would); a flipped DCCLK2_N and MCLK are reported by name |
| Order hypotheses | ADC: "neither" in A and B, as it must be (the bench scrambles the pins; "design" / "reversed" / unresolved pair covered by the unit check). DAC: "undecided" in A and C; in B the bench puts the clock copy on N16 and the premise check reports it |
| Hidden balls never driven | 0 differences between ball and board level on all 27 (pull-strength board drivers; the checker reports an injected driver: 13..20 events). The ports are Verilog inputs, so in RTL this cannot fail; the fitted design is covered by the pin check (section 8) |
| FRM | driven only inside read frames: 0 violations |
| Clock ball | found in A and B; 64.5158 MHz measured against the bench's 64.5161 MHz; C: "no clock" reported, read-out unaffected |
| DCO ball | found in A, B, C; count equal to the clock's (33729 / 33729) |
| Data balls | the 8 found in A, B, C; static balls and their levels right (17 or 18 balls) |
| Named input | FP_CLK 0.9985 MHz (bench 1 MHz, one edge of latency); static named inputs count 0 |
| Oscillator | 81.794 MHz measured (bench 81.794), C_OSC = CNT[61]; C: C_OSC 0, STATUS bit 2 stays 0 |
| Clock / DCO correlator | duty 0.500 / 0.500; differ 0.155 (bench 0.155 = 28 deg) and 0.297 (0.297 = 53 deg) |
| CLR | all 68 counters 0 after it; the 16th gate of a run holds one gate's count |
| Pin order | D15_D14 .. D5_D4 right in A and B (strong tone orders the top four: rho of the odd bit 0.0030, 0.0218, 0.0908, 0.3599 in A; no signal orders the next two); D3_D2 / D1_D0 found as a pair and flagged low confidence (rho 0.987 against 1.00: not resolvable in 0.5 ms) |
| Odd / even phase | rising DCO edge in A, falling in B, as the bench is built; with B_DLY the other edge, same pin order |

Independent review of the RTL, the pin check and the test (ECC code-reviewer, 2026-12-07): no way
found to enable FRM outside a read frame that starts with 0xA7; no framing or indexing error.
Its findings and what was done:
- A foreign frame that happens to start with A7 and a read bit would be answered (1 in 512 per
  random frame). Accepted: only the M3 probe may clock DSPCK while this bitstream is loaded
  (section 2.6); DSPCS has R239.
- A channel that stops before the gate closes keeps its gate flip-flop set; its next edge counts
  once even after CLR. Documented (4.1): one stray count on bursty signals; read twice if in doubt.
- CLR, near-miss magic bytes, short frames, clocks without select, address wrap were untested:
  tests added (the 11 checks above the first 67).
- The pin check trusted whatever reports it found: it now fails if the .rbf is older than the fit
  report or the fit report older than the .qsf; the build deletes its directory first.
- Not done: simulation of the fitted netlist.

## 8. Build (Quartus Prime Lite 25.1std.0, `quartus/build_disc.sh`)

Image `q705fpga-qbase:1` + volume `q705fpga-quartus` read-only, no network. 0 errors, 26 s.

**Revision 3 (AMS plain input, VERSION 0x4D320340), built twice with the same result:**
6 323 logic elements (26 %), 2 637 registers, 62 pins; **compressed .rbf 257 835 bytes, CRC-32
`c60f3269`**; Fmax slow 100 C: DSPCK logic 37.42 MHz (constraint 25 MHz), oscillator logic
155.0 MHz (constraint 80 MHz), first counter stage of every ball >= 210 MHz; setup and hold met
in all three corners (worst hold +0.265 ns); the oscillator-atom item unchanged (-8.730 ns);
8 453 warnings. **Pin check PASS, 279 checks**: 27 / 27 hidden balls plain inputs; 34 named
inputs, **8 with the weak pull-up**; AMS, NASBS, DCCLK1_P, DCCLK1_N, DCCLK2_P, DCCLK2_N with
"Weak Pull Up: Off" in the fit report; self-test **15 of 15** (new: a pull-up on AMS; the
self-test now also requires the undamaged reports to pass).

The table and the list below are the record of revision 2. "Before" = the first version of
today (26 hidden balls, 14 pull-ups, VERSION 0x4D320140).

| Item | Before | Now (revision 2) |
|---|---|---|
| Logic elements | 6 271 / 24 624 (25 %); 2 603 registers | 6 333 (26 %); 2 637 registers; no memory, multiplier or PLL |
| Pins | 61 / 151: 60 inputs + FRM | 62 / 151: 61 inputs + FRM |
| Compressed `.rbf` | 256 767 bytes, CRC-32 `cd7d30cc` | **258 031 bytes, CRC-32 `166b9fe2`** (limit 524 280; stock 348 812) |
| Fmax, slow 100 C | DSPCK logic 38.2 MHz; oscillator logic 140 MHz; first counter stage >= 196 MHz | DSPCK logic 37.15 MHz (constraint 25 MHz); oscillator logic 174.6 MHz (constraint 80 MHz); first counter stage of every ball >= 191.6 MHz (needed 64.5 MHz) |
| Setup / hold | met in all three corners (worst hold +0.271 ns) | met in all three corners (worst hold +0.235 ns) |
| Remaining timing item | minimum period 21.23 ns inside the oscillator atom | unchanged: minimum pulse width / period 21.23 ns of the oscillator atom against the 12.5 ns clock (slack -8.730 ns): inside the atom, oscena is tied high; reported by Quartus as "timing requirements not met" |
| Warnings | 8 329 (8 316 clock-assignment) | 8 453, of which 8 440 are about nodes "determined to be a clock" without an assignment: the ripple stages, on purpose (`ic705_disc.sdc`) |

**Pin-direction check** (`quartus/check_pins.py`, part of the build; the build fails without its PASS
line; result in `out/fpga/reports/ic705_disc.pincheck.txt`): **PASS, 278 checks** (before: 276).
- **27 / 27 hidden balls are plain inputs**: no pull-up, no bus hold, the bank's IO standard
  (N1: `HB_N1`, input, 1.8 V).
- 34 named balls are inputs, **9 with the weak pull-up**; NASBS, DCCLK1_P, DCCLK1_N, DCCLK2_P,
  DCCLK2_N have "Weak Pull Up: Off" in the fit report; user outputs: FRM only (tri-state
  primitive, weak pull-up); bidirectional pins: 0.
- 71 unused I/O balls "RESERVED_INPUT" (tri-stated), none with a pull-up, none driving.
- .qsf and fit report: "Reserve all unused pins = As input tri-stated"; device options: passive
  serial, DCLK and DATA0 "As input tri-stated", INIT_DONE off.
- Only non-user output entry in the .pin file: TDO.
- Self-test: 14 of 14 deliberately damaged reports rejected (hidden ball as output, pull-up on a
  hidden ball, pull-up on N1, N1 left unassigned, pull-up on DCCLK2_N, pull-up on NASBS, MCLK
  without its pull-up, pull-up on an unused ball, nCEO driving, active serial, DCLK driving
  ground, a second output, FRM without tri-state, a bidirectional named ball).

The full design's build got the same kind of check for its configuration balls on 2026-12-07
(`check_pins.py --full`, STATUS.md).

Found on the way (first fits of this top, and the full design's first fit of today): with Quartus'
default configuration scheme the fitter sets **"DCLK: As output driving ground"**. The option that
changes it is `CYCLONEIII_CONFIGURATION_SCHEME "PASSIVE SERIAL"` (`CYCLONEII_...` is silently
ignored for this family).

## 9. Limits and open risks

Only the radio can settle these:

1. **Does the ADC run at all in this state?** Its control pins float (rule 1) and its SPI master,
   the IF-DSP, is in reset. The data sheet defaults say yes [D: AD9266 Rev. B Tables 8, 14;
   DATASHEET_CHECK 8.1], if the part is an AD9266 (read from board photos). Without an SPI
   write the DCO edge coincides with the data transition (register 0x17 default): the pair
   sampler's three phases are there for that. If the DCO is silent, M2 still
   finds the clock ball and every static level, and the question moves to the ADC control balls.
2. **Is the TCXO running** with only PWRS on (the stock firmware initialises the RF unit before it
   configures the FPGA; DSP_FPGA_BOOT 8)? If no hidden ball toggles, that is the first suspect.
3. **Can a test tone reach the ADC?** The front-end switches (RXATTS, RXTHRUS, TXFS, HF_FILS) belong
   to the IF-DSP or float here. Without a signal the clock, DCO, data-pin set and low bits are still
   found; the order of the upper pins needs a signal (or a later bitstream that supplies MCLK).
4. **FRM as a data line**: P2_9 must read what A3 drives through R536 with the DSP inputs on the
   net. The ID word settles it in the first frame.
5. **Pull levels**: that the 8 pulled-up nets have no stronger pull-down than the drawing shows;
   that the regulators run properly with SYNC / MODE held low for a whole session (a documented
   mode [D], but the 1.0 V rail's ripple in power-save is given only as a typical value, 2.3);
   that AMS really sits low; what HF_FILS settles at. All readable on the channels except the
   regulators' behaviour, for which the supply current and the link are the indicators.
6. **Internal oscillator**: frequency and whether it runs. Nominal 80 MHz, no guaranteed range
   in any Intel document [D, 2.1]; the timing model limits its own enable register to 21.23 ns,
   which may mean the real frequency is below 80 MHz. Nothing depends on it.
7. **Pair sampler phase** (4.4): uncalibrated; three phases are available.
8. **Data-sheet facts**: checked in `DATASHEET_CHECK.md`; result table in `STATUS.md`. Still
   [R]: the AK4951's reset state (AKM data sheet missing). It bears on FRM only (2.6).
13. **The DC-DC sync frequency of Icom's bitstream cannot be read with this bitstream**: the
    FPGA is the only driver of DCCLK1_P/N and DCCLK2_P/N, so channels 56 .. 59 read low and
    count 0 here (anything else is an abort). The counters would resolve it (1 Hz at a 1 s
    gate); the measurement needs an oscilloscope on the radio running Icom's firmware
    (STATUS.md, "DC-DC sync outputs").
11. **N1** (channel 60): function unknown. With N1 there are 14 stubs on the 1.8 V banks against
    13 AD9266 lines in the guess.
12. **DAC bit order**: not measurable by this bitstream (section 6, item 7).
9. **Not simulated**: the fitted netlist (only RTL), the bitstream itself, the CPU side. The pin
   check reads the fitter's own reports; it does not inspect the .rbf.
10. The `.rbf` is LSB-first per byte; `dspprobe.py mkimg` already handles that for `fpga_cfg`
    step 3.

## 11. M3 result on the radio (2026-12-08, `out/radio2/fpga_disc.txt`)

Run: `fpga disc DISC.RBF version=0x4D320340 LOAD-OWN-IMAGE` (ic705_disc.rbf 257 835 B, CRC
c60f3269). Link ok (ID 705d15c1 x3, VERSION 4d320340, scratch ok, wrong magic -> ffffffff), 256
LEVEL polls, gates 100 / 1000 ms, abort criteria PASS (DCCLK1_P/N, DCCLK2_P/N, NASBS low and
still), ICOM's bitstream restored afterwards (CONF_DONE after 348 888 bytes). Raw block
`\DIAG\DISC.BIN` (2692 B, layout 2, crc32 968b757c) is on the radio's SD card and **has not been
analysed at first** (only the console lines); it was fetched and decoded later the same day: 11.3a.
Tag **[M]** = measured on this radio. (The pair sampler channels 62 / 63 were not run: both 0.)

### 11.1 What toggles (7 of 27 hidden balls)

| ch | ball | bank | 1 s gate | 100 ms gate | / clock ball (1 s; 100 ms) | high in polls | reading |
|---|---|---|---|---|---|---|---|
| 21 | **T9** | 4 | 64 466 290 | 6 412 713 | 1 | 136 / 256 | **the 64.512 MHz clock** (TCXO X411 via IC412) [M] |
| 12 | **T8** | 3 | 64 466 290 | 6 412 713 | 1 | 128 / 256 | **same frequency, ±1 count: the AD9266 DCO** (sample clock = TCXO) [M freq; ball role from the layout: T8 via -> R477 at IC471, `p61 640 440 150 150 700`] |
| 4 | **R3** | 3 | 64 466 291 | 6 412 712 | 1.000 000 | 118 / 256 | ADC data pair toggling on every sample = a pair whose two bits are always complementary |
| 8 | **R6** | 3 | 64 466 290 | 6 412 713 | 1.000 000 | 122 / 256 | the same |
| 9 | **T6** | 3 | 58 427 982 | 5 886 749 | 0.9063; 0.9180 | 112 / 256 | data pair, mostly complementary |
| 10 | **R7** | 3 | 34 367 561 | 3 531 725 | 0.5331; 0.5507 | 106 / 256 | data pair, random bits (0.5 x fs expected for two independent random bits) |
| 11 | **T7** | 3 | 31 320 182 | 3 118 350 | 0.4858; 0.4863 | 109 / 256 | the same |

**58.43 / 34.37 / 31.32 MHz are not clocks of other parts** (DV-DSP, Bluetooth, WLAN): (1) the
balls T6 / R7 / T7 go through R479 to IC471 only, the 32-pin QFN the audit identified as the ADC
(`p61 640 440 150 150 700`, re-viewed 2026-12-08; audit 2.3); (2) their rate relative to the clock
ball changes between the two gates by 0.1 .. 3 % (a clock would keep it to 10^-6); (3) the ratios
0.906 / 0.533 / 0.486 are not small fractions. They are **rising-edge counts of interleaved ADC data
lines carrying noise** (two bits per DCO period on each line, so at most one rising edge per sample).

### 11.2 The ADC bit order: reversed against the full design's guess [M, by inference]

Along R478 / R479 the balls run T7, R7, T6, R6, T5, R5, T3, R3, so the order is either the full
design's (R3 = D1_D0 .. T7 = D15_D14) or exactly reversed (audit 2.3). The counts decide:

| ball | reversed order | activity | fits? |
|---|---|---|---|
| R3 | D15_D14 | complementary every sample | yes: offset binary just below (or above) mid-scale, D15 = 0 / D14 = 1 (or 1 / 0) |
| T3, R5, T5 | D13_D12, D11_D10, D9_D8 | static | yes: all six bits equal (1 below mid-scale, 0 above) |
| R6 | D7_D6 | complementary every sample | yes: the value stays inside one 64-LSB window |
| T6 | D5_D4 | complementary 91 % | yes: noise of roughly ±10 LSB inside that window |
| R7, T7 | D3_D2, D1_D0 | random | yes |

In the old order the least significant pair (R3) would be a clean clock with three static pairs
above it and the noise in the MSBs: impossible for an ADC. So **R3 = D15_D14 ... T7 = D1_D0**; the
input is offset binary (the AD9266 default) and sits about 64 .. 127 LSB (16-bit) from mid-scale
with no signal. The full design's .qsf is changed accordingly (2026-12-08). DISC.BIN: T3 / R5 / T5
read low, so the offset is positive (11.3a). Still open: which half of the DCO period carries the
odd bit (the pair sampler was not run; the design keeps the data-sheet assumption).

### 11.3 What stayed static (20 hidden balls)

J2, J1, P2, P1, **N1** (bank 2); T3, R5, T5 (bank 3: the ADC's upper pairs, 11.2); R11, T11, R12,
T12, R13, T13, T14, T15, N15, N16, R16, P16 (banks 4 / 5: the DAC data lines, IC401). Expected for
the DAC (its only driver, the FPGA, was listening) and for the guessed ADC control lines (the FPGA
drives SCLK / SDIO / CSB; OR is low without overload). Which level each one held is in DISC.BIN.
HF_FILS (ch 34) read high in 256 / 256 polls: R_PU against the board side, no expectation (2.3).

### 11.3a Levels from DISC.BIN (fetched 2026-12-08, decoded: `out/radio2/DISC_levels.txt`, script `out/fpga/disc_levels.py`)

The FPGA had no pull on any hidden ball, so each level is the board's own [M]:

| balls | level (of 256 polls) | consequence |
|---|---|---|
| T3, R5, T5 (ADC D13..D8 pairs in the reversed order) | **low 256** | the ADC sits just **above** mid-scale: D15 = 1, D14..D8 = 0, about +64 .. +127 LSB (16-bit) with no signal; fits 11.2 |
| **J2, J1, P2** | **high 256** | **contradicts J2 = SCLK and J1 = SDIO**: the AD9266 holds SCLK/DFS and SDIO/PDWN with 30k pull-downs [D, DATASHEET_CHECK 12], so something else holds J2 / J1 high (board pull-ups or another driver). P2 high fits CSB (30k up) but proves nothing alone |
| P1, N1 | low 256 | OR (low without overload) or a pulled-down control pin: undecided |
| all 12 DAC balls (R11 .. T15, N15 N16 R16 P16) | **high 256** | the AD9706 data inputs have no pull [D]; 12 of 12 steadily high means something holds them (pull-ups in the hidden block, or a driver) |
| HF_FILS | high 256 | with the FPGA's weak pull-up: no expectation (2.3) |
| AMS, NASBS, DCCLK1_P/N, DCCLK2_P/N | low 256 | board pull-downs, as drawn |
| RBT_DI_DV, RBT_CS_DV, HSK0, DFX_TXIF, PSVS, RBT_*_IF | high 256 | R657 / pull-ups / DSPs in reset; PSVS = CPU high |
| RBT_CK_DV, RBT_DO_DV, FP_STB / CLK / TXD | low 256 | C5517 in reset; sub-CPU link idle |

Consequence for the full design (2026-12-08): the bank-2 balls and the 12 DAC balls are **not driven
at all** (ic705_fpga_top.v `ADC_SPI_EN = 0`, `DAC_DRIVE = 0`); the old design drove J2 low as "SCLK"
against whatever holds it high. Receive needs neither: undriven, the AD9266 stays in pin mode,
which is the state these data were taken in.

### 11.4 The 64.466 MHz reading is a gate-length effect, not a time-base error

The gate is timed with `pr_ms()` (`main/diag/m_boot_glue.h` disc_gate: open, loop `while (pr_ms() - t0
< ms)`, close; `main/diag/plat.c` ms_now() on CCNT at 384 MHz from the 48 MHz crystal X701): t0 is read
at a random point inside a millisecond, so the real gate is between ms - 1 and ms milliseconds
(plus the ~25 us of the bit-banged close frame). With 64.512 MHz the counts give 999.291 ms and
99.403 ms: both inside that window. The 1 s count therefore bounds the clock to 64.466 .. 64.531
MHz (-0.07 / +0.03 %); it does not show a CPU time-base error, and the TCXO's real error (ppm) is
far below this resolution. Ratios between channels of the same gate are exact: **internal
oscillator / T9 = 61 786 654 / 64 466 290 = 0.95843 -> 61.83 MHz** with a 64.512 MHz TCXO (the
handbook's "80 MHz" is not met; DATASHEET_CHECK 7). For ppm-level numbers the probe would have to
time the gate in CCNT cycles and store them (a DISC.BIN layout change, not done here).

## 10. Files

| Path | What |
|---|---|
| `model/m2_map.py` | every ball, channel numbers, protocol constants: the single source |
| `model/gen_m2.py` | generates the top and the .qsf; `--check`, `--table` (2.5), `--stock` (2.3) |
| `model/m2_analyze.py` | reference analysis (section 6), expected-level check, ADC / DAC order hypotheses |
| `rtl_m2/ic705_disc_top.v` | pad-level top (generated) |
| `rtl_m2/disc_core.v` | SPI slave, registers, level sampler, correlator, pair sampler |
| `rtl_m2/disc_chan.v` | edge counter (`disc_chan`) and ripple counter (`disc_rip`) |
| `rtl_m2/disc_osc.v`, `disc_dly.v` | internal oscillator, delay cells |
| `sim/tb_disc.sv`, `sim/test_disc.py` | board model and test (Icarus); part of `sim/run_all.sh` |
| `quartus/ic705_disc.qpf / .qsf (generated) / .sdc` | project |
| `quartus/build_disc.sh`, `quartus/check_pins.py` | build and pin-direction check |
| `out/fpga/qbuild_disc/quartus/output_files/ic705_disc.rbf` | the bitstream (not in the source tree) |
| `out/fpga/reports/ic705_disc.*` | summaries, the .pin file, the pin-check result |
