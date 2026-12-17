# The hidden converters (ADC, DAC, attenuator) and the primary SPI of the IF-DSP

Written 2026-12-07. Analysis only: our programs do not use the primary SPI and this file does not
change that. Nothing here was measured on a radio.

Tags: **[C]** seen on a schematic crop (service manual PDF page, region `x y w h` in points for
`tools/smview.sh crop`); **[D]** read in a data sheet (document + page); **[I]** derived from ICOM's
IF-DSP program 3.06 (address = short-word address in the listing `r1_306.lst` (local RE notes, not published),
written without the leading `sw:00`; the boot kernel in `kernel.dis` there); **[G]** guess.
Documents: HWR = ADSP-214xx hardware reference rev 1.1 and DS = ADSP-21477/21478/21479 data sheet rev. E
(local text copies `hwr.txt`, `ds21478.txt`); TPA0211 = TI SLOS275E
(`docs/datasheets/tpa0211.pdf`, downloaded 2026-12-07).
**Not available:** the AD9266 and AD9704/05/06/07 data sheets. Two download attempts from analog.com
failed (HTTP/2 stream reset, then a time-out with 0 bytes); no local copy exists. Every statement that
would need them is marked *unverified* and is NOT filled in from memory. NJG1650 (not on the allowed
sites) likewise.

## 1. Wiring [C]

| Fact | Where |
|---|---|
| Sheet 2/8 hands to sheet 3/8 (ADC / DAC) exactly: DACTLS, RXATTS, TXFS, RXTHRUS, SCS_ATT, SCS_DAC, RBT_DO_IF, RBT_CK_IF (all drawn as outputs of 2/8) | p81 `790 676 310 70` |
| To sheet 4/8 (FPGA): SCS_ADC (output), RBT_DI_IF, RBT_CK_IF / RBT_DO_IF / RBT_CS_IF (bidirectional symbols), HSK0. SCS_ADC is NOT in the 3/8 group | p81 `790 676 310 70`; p83 `940 255 230 60` (FPGA side: SCS_ADC input) |
| RBT_DO_IF = ball J1 DPI_P01 (R233 22 R, C233 100 pF); RBT_CK_IF = J2 DPI_P03 (R234, C234) | p81 `245 612 130 160` |
| RBT_DI_IF = K1 DPI_P02 (R236); RBT_CS_IF = K2 DPI_P04, direct | p81 `370 640 110 130` |
| RBT_CS_IF also = ball B1 ADDR0; HSK0 = A13 DATA2 (R217), HSK1 = A12 DATA1 (R218), RTD = A11 DATA3 (R219, R209 100 k up), SCS_ADC = A10 DATA7, SCS_DAC = B10 DATA6, RXTHRUS = B11 DATA5, TXFS = B8 DATA4 | p81 `365 252 140 100`, `390 190 130 110` |
| SCS_ATT = D3 ADDR1 (R215 22 R, C232 100 pF), PDN_CODEC2 = D2 ADDR4, DACTLS = D1 ADDR6, PDN_CODEC1 = C2 ADDR3, RXATTS = C1 ADDR2 (R216), PSVS = B14 DATA0; FLAG1 B13, FLAG2 E14, FLAG3 C12 not connected | p81 `240 252 135 100`, `120 350 200 135` |
| On sheet 3/8 only TXFS (R441 1 k, C441), RXATTS, RXTHRUS (to IC441 / IC442 NJG1650HB6) and SCS_ATT (a wire into the undrawn part) are drawn; SCS_DAC, DACTLS, RBT_DO_IF, RBT_CK_IF do not appear as words on p82 | p82 `60 640 300 110`; word list of p82 |

Not re-read here (audit only): FPGA ball numbers (C14 for SCS_ADC, D9 / C9), the pad values around
IC441 / IC442. The board layout p61 (IC401 = DAC, IC471 = ADC, 32-pin QFN) is the task brief's
statement; not checked here. No converter part number is printed anywhere [C per the audit].

## 2. What ICOM's program sends over the primary SPI [I]

### 2.1 Building blocks

| Routine | What it does |
|---|---|
| `12cef5` send byte | waits SPISTAT bit 0, then bit 3 clear; `SPICTL = 0x200 \| 0x5005 = 0x5205`; `TXSPI = byte`; waits bit 0. 0x5205 = SPIEN, SPIMS (master), MSBF, WL 00 = **8 bits**, CPHASE 0, CLKPL 0 (clock idles low), SENDZ, TIMOD 01 [D HWR A-223..A-225 table A-115]. Every caller passes 0x200 |
| `12cf69` / `12cbd2` receive byte | `SPICTL = 0x5204` (TIMOD 00), reads RXSPI |
| `SPIBAUD` | 10 in every set-up (`12cc82`, `12d1ab` ...). Bit rate not derived here |
| selects | **flags only**: SCS_DAC = FLAG6 (`12d2e3` low, `12cb9b` high), SCS_ADC = FLAG7 (`12d10a`, `12cba6`), SCS_ATT = FLAG9 (`12d0ac` low, `12cbb1` high), RBT_CS_IF = FLAG8 (`12cfa3` / `12cbc7` low, `12cbbc` high). `SPIFLG` is written 0 in the byte mode (`12cc82`), so no SPI_FLGx output is used; DPI_P05's source SPI_FLG0_O is never enabled |
| pins | `12d897` (from `12cde1`): DPI_P01 = SPI_MOSI_O with enable HIGH, P02 input -> SPI_MISO_I, P03 = SPI_CLK_O with enable SPICLK_PBEN_O, P04 = FLAG8_O with enable HIGH [D HWR tables A-113, A-114]; so RBT_CS_IF is FLAG8 on both balls (allowed: "the output is driven from both pins", HWR p.24-31) |

### 2.2 The transfers

| # | Target | Select during the bytes | Bytes on RBT_DO_IF (MSB first) | Routine | Sent when |
|---|---|---|---|---|---|
| 1 | attenuator | **none** (SCS_DAC, SCS_ADC, RBT_CS_IF high; SCS_ATT low = idle). After the byte: SCS_ATT high, then low again (a strobe) | 1 byte = `v` if v < 60, else `v - 60`. With it the RF switches: v < 60: TXFS low, RXATTS low, RXTHRUS high; v >= 60: TXFS low, RXATTS high, RXTHRUS low | `12d0be` | start-up, v = 0 (`124ef4` from `128b7a`, **before** HSK1 goes low at `128bbe`); at run time from `125060` in `FUN_124f34` (called at `12b0f8`, `12b248` in `FUN_12ae93` <- `1256c8`), value from `DM(0xB283D)`: a level loop, law not extracted |
| 2 | "ADC" | SCS_ADC low for 3 bytes, then a wait (32 loop passes), high | 24 bits: bits 23..8 = register, 7..0 = data. Init list: `000800 000901 000B00 000D00 001000 001481 001500 001600 001700 002A01 010101 00FF01` | `12d11c`; list in `12d195` | once per boot (`126445`), see 2.3. SPIEN is switched off and on around the list |
| 3 | "ADC" on / off | as 2 | on: `000800 00FF01`; off: `000801 00FF01` | `12d292` / `12d241` | when bit 22 of command word 00 ("receive on") changes (`126336`..`126360` in `FUN_126306` <- `126f7d`) |
| 4 | "DAC" | SCS_DAC low for 2 bytes, wait, high | 16 bits: 15..8 = register, 7..0 = data. Init: `0001 0200` | `12d2f5`; `12d34c` | once per boot (`12644c`) |
| 5 | "DAC" on / off | as 4 | on: `0001`; off: `000F` | `12d3e3` / `12d39c` | when bit 23 of word 00 (transmit) changes (`126306`..`12632c`) |
| 6 | flash IC553 | RBT_CS_IF low | `03 aa aa aa`, 1 byte read and dropped, then n bytes read: 8 bytes each at 0x040000, 0x180000, 0x080000 (the region tags) | `12cfb5`; `127370`, `12738f`, `1273b1` | once per boot (`12643e` -> `1273d0`) |

Not on any call path found (no call and no address constant refers to them in `r1_306.lst` / `r1.dis`),
but **present in ICOM's image**: page program `12d450` (06; 02 + address + data; 05 polling; 04), erase
D8 `12d4dc` (argument << 16), erase 52 `12d545` (<< 15), erase 20 `12d5ae` (<< 12), **chip erase C7
`12d617`**, status read `12d040`, one-byte command `12d088`; a DMA read state machine `12ce85` with the
32-bit set-ups `12cc1f` / `12cc50`; a long read from 0x180008 that toggles FLAG0 (`1273eb`). This is why
"copy ICOM's SPI code" is not an option for us: the erase code comes with it.

DACTLS (FLAG14) is cleared once at start (`127698`) and never written again: static low.

### 2.3 Order at start-up

1. `127603` (from `128b57`): SYSCTL bit 20 cleared, `|= 0x600000`; FLAG11 / FLAG12 read as straps; flags
   1..14 made outputs; levels: HSK1, HSK0, RTD high, TXFS low, RXTHRUS, SCS_DAC, SCS_ADC, RBT_CS_IF
   high, SCS_ATT, RXATTS, PDN_CODEC1 / 2, AFOS, DACTLS low.
2. `12cde1` (`128b5e`): SPI master set-up (`12cc82`: SPICTL 0x1205, SPIBAUD 10) and the pins (`12d897`).
   From here ICOM's program drives RBT_DO_IF, RBT_CK_IF and RBT_CS_IF - **before** it pulls HSK1 low,
   i.e. while the CPU still clocks the flash in boot route 1.
3. Codecs (`1279fe`), attenuator = 0 (`128b7a`), ... HSK1 low (`128bbe`).
4. Later, in the handler of command word 02 (`126414`; the word table is at 0xB2C02 + opcode): the first
   word whose bits 5..4 = 2 (FPGA boot route 2; firmware-main: `020000A0`) runs `12cde1`, the three flash
   tag reads, the ADC list, the DAC pair, and then **HSK1 high** (`126453`).

So: converter set-up once per boot, tied to boot route 2; ADC / DAC power words on receive / transmit
changes; the attenuator repeatedly at run time; nothing on band or mode changes. The ADC, DAC and
attenuator routines never touch FLAG8; the flash is kept out of their transfers only by FLAG8 being
left high by the last flash routine (they share clock and data).

**Corrections of 2026-12-07 (night), from `ICOM_FINDINGS.md` [I]:** the table at DM 0xB2C02 is a PACKED block of the
stored words (word 22 = b2c0c, 23 = b2c0d, 50 = b2c1e, 01 = b2c03), not "0xB2C02 + opcode"; the HANDLER table is DM
0xB2AFA + opcode. The word-00 handler is `12636d` (`126306` is the ADC / DAC power routine run from the main loop),
the word-02 handler `126415`. TXFS / RXATTS / RXTHRUS are also written by the word-00 handler (`126391..126397`).
One attenuator step = 0.5 dB; the value comes from the level loop and is never below (255 - RF gain) x 0.48235:
ICOM's RF gain IS this attenuator.

## 3. What the parts most likely are (all [G] unless tagged)

- **Attenuator** (SCS_ATT): one byte shifted with no select, then a strobe: a serially loaded step
  attenuator with a latch-enable input. 60 as the border where the switched pad comes in (about 30 dB
  computed from R445..R450 by the audit) suggests 0.5 dB units. Part and power-up state unknown.
- **"ADC"** (SCS_ADC): 16-bit register address + 8-bit data, addresses 08, 09, 0B, 0D, 10, 14, 15, 16,
  17, 2A, 101 and a closing FF = 01 after every group. From the code alone [I]: register 08 = 00 is the
  running state, 08 = 01 the "receive off" state. Working hypothesis from the older notes: AD9266.
  *Unverified*: register names, whether these values equal the part's defaults (data sheet not obtained).
  SCS_ADC is wired to the FPGA only [C], so either the FPGA passes it on to the converter (the data and
  clock wires do reach sheet 3/8 [C]), or these registers are (also) read by the FPGA.
- **"DAC"** (SCS_DAC): 8-bit register + 8-bit data; register 00 = 01 in use, 0F when not transmitting,
  register 02 = 00. Hypothesis AD9706; *unverified*.
- **DACTLS**: a static mode / sleep pin of the DAC.

## 4. Can reception work without any of it?

What our receive-only program does today: TXFS low, RXTHRUS high, RXATTS low (the straight path,
exactly ICOM's v < 60 state [I `12d0df`]), selects at ICOM's idle levels, no byte sent.

| Item | Needed for receive? | Basis |
|---|---|---|
| DAC words, DACTLS | no | transmit only [I] |
| ADC power word (08 = 00) | only if the part does not start in that state | ICOM writes it once in the list and again on "receive on"; default *unverified* |
| The other ten ADC words | unknown | all constants; whether any differs from the default (output format, clock options) is the data-sheet question, *unverified*. If the part is not an AD9266 the question is open anyway |
| Attenuator byte | reception as such no; the level yes | ICOM starts with 0 and then steers it; the power-up attenuation of the part is unknown, up to about 30 dB of sensitivity could be missing [G] |
| Warm start | not needed at all | the converters are on rails that stay up while the DSP is reloaded (DRESD) [G for the rails]: if ICOM's program ran since power-on, its settings are still in the parts |

So the honest answer is "not known from documents"; section 7 says what settles it. The warm-start
row gives a first on-radio receive test of our program that needs no SPI at all.

## 5. Our pin set-up and the RBT_CS_IF hand-over (audit items 1 and 2)

`src/board.inc` (dsp_rx). The copied `tools/sharc/examples/ic705_dsp.inc` (dsp_min, dsp_radio) keeps
ICOM's master values and must not go to a radio. Checked on every run by `tools/pincheck.py`
(`check.sh` step 9).

Register layout [D HWR A-213..A-220]: SRU2_PINx / SRU2_PBENx hold 6-bit fields, pin k of a register
at bits 6k..6k+5. Old `SRU2_PBEN0 = 0x0004C001`: P01 = 1 HIGH, P02 = 0, P03 = 0x0C SPICLK_PBEN_O, P04 = 1
HIGH, P05 = 0. Old `SRU2_PIN0 = 0x189D7556`: P01 0x16 SPI_MOSI_O, P02 0x15 SPI_MISO_O, P03 0x17 SPI_CLK_O,
P04 0x27 FLAG8_O, P05 0x18 SPI_FLG0_O. The audit's decode was right, with one correction: an undriven
DPI pin does not float, it has an internal pull-up of 26..63 k [D DS table 11 p.17, note p.16].

| Pin | Net | ICOM at start [I `12d897`, `12d87a`, `12dbbd`] | Ours before | Ours now (source / enable -> state after init) |
|---|---|---|---|---|
| DPI_P01 | RBT_DO_IF | SPI_MOSI_O, driven | driven (SPI off: level undefined) | LOW / LOW -> input, pull-up |
| DPI_P02 | RBT_DI_IF | input | input | LOW / LOW -> input |
| DPI_P03 | RBT_CK_IF | SPI_CLK_O, driven while the master is enabled | not driven | LOW / LOW -> input, pull-up |
| DPI_P04 | RBT_CS_IF | FLAG8_O, driven high | driven with FLAG8 | LOW / LOW -> input |
| DPI_P05, P06, P08 | DSPCK, DSPCS, DSPR | inputs | inputs | inputs |
| DPI_P07 | DSPX | SPIB_MISO_O, driven | same | same |
| DPI_P09 | not connected | reset default | same | same |
| DPI_P10 / P11 | SCL2 / SDAT2 | TWI open drain while IC301 is addressed, else inputs | inputs always | as ICOM |
| DPI_P12 | PSVS | input | input | input |
| DPI_P13 / P14 | SCL / SDAT | TWI open drain, source LOW | TWI enables, but source TIMER0_O / TIMER1_O (reset value of SRU2_PIN2) | TWI enables, source LOW [D HWR A-217] |
| DAI_P02, 03, 05, 10, 12, 13, 20 | DCX_REC, DFX_TXIF, DCX_LAN, DCX_FMT, DAX_DET2, DAX_DET1, DDX_DVI | driven | same values | unchanged: driven (enable HIGH [D HWR table A-81]) |
| DAI_P01, 04, 06..09, 11, 14, 19 | FPGA / codec / CPU outputs | inputs | same | unchanged: inputs |
| FLAG8 (ADDR0) | RBT_CS_IF | output high | output high from the first FLAGS write | **input**, then output high after word 02 route 2 |
| FLAG9 | SCS_ATT | output low (idle of a strobe) | low | low (kept: it selects nothing, see 2.2 row 1) |
| FLAG6, FLAG7 | SCS_DAC, SCS_ADC | high | high | high |
| FLAG14 | DACTLS | low, never changed | low | low |
| FLAG11 / 12 | PDN_CODEC1 / 2 | low, then high in sequence | high at once | low, then high in ICOM's order |
| FLAG13 | AFOS | low until the speaker is switched on | high at once | low until the codecs are set, then high |

**Why RBT_CS_IF is handled this way.** The net has three possible drivers: ball B1 (ADDR0 / FLAG8), ball
K2 (DPI_P04, which is also the SPI slave-select input of the boot) and the FPGA's bidirectional port [C].
- While the boot ROM and the kernel receive the stream, something holds the net low. DS table 11 p.16
  gives ADDR23-0 as "High-Z / driven low (boot)" [D]: read literally, the DSP's own ADDR0 does it from
  reset until SYSCTL is written. But ICOM's kernel writes SYSCTL `|= 0x600000` as its first action
  (`8C005 CALL 8C095`), which turns ADDR0 into the FLAG8 **input**, and it still receives all blocks. So
  during the rest of the stream the net is held low from outside: the FPGA drives RBT_CS_IF in boot
  route 1 [inference from I, not proven].
- ICOM's program then drives FLAG8 high (`127659`, `127686`) and enables DPI_P04 (`12d897`) before HSK1 is
  low, i.e. possibly against the FPGA for the time the CPU needs to react. We do not copy that.
- In route 2 the FPGA must treat the net as an input: ICOM's program pulls it low itself to read the
  flash (`12cfa3`) and its first SPI use waits for the route-2 word (`126414`).

Rule implemented (`rbt_cs` in `src/board.inc`): FLAG8 is an input after `board_init`; the first command
word 02 whose bits 5..4 = 2 sets the value bit and then the enable (driven high); any word 02 with
another route releases it; the value bit is never cleared, DPI_P04 never driven. The link is started
before HSK1 goes low so that the CPU's `020000A0` (sent in answer to HSK1 low) is caught. Residual
risk: between the FPGA's switch to route 2 and our drive (the rest of `board_init`, about 40 ms in the
runner) the net is held high only by the two internal pull-ups (13..31 k together; the data sheet
says such a pad settles at 2.3..2.7 V and that external resistors are to be used to hold a net,
p.16 note [D]) - a valid high but a soft one; no external pull-up is drawn on the net [C per the audit]. Measurement 2 of
section 7 decides whether driving earlier is safe.

The boot kernel (`src/boot_kernel.asm`): SYSCTL = 0x600000 before `BIT SET FLAGS 0x30`; without it the
write went to the unconnected FLAG2 ball [C], [D HWR p.24-30 table 24-15], and R331 alone held HSK0 high.

## 6. Design options for our program, with the flash-erase risk

IC553 holds both DSP programs, the DSP data and the FPGA bit stream. A NOR flash acts only on bytes
clocked while its select is low [G: generic; IC553's type and data sheet were not looked up]. For all
options: transfers only in route 2, only with RBT_CS_IF driven high by FLAG8 and read back high.

| Option | How | Erase risk | Other cost |
|---|---|---|---|
| A. Bit-banged, SPI peripheral left disabled | one routine `conv_write(table)`: DPI_P01 / P03 driven only inside it, data and clock made from the constants LOW / HIGH in SRU2_PIN0 (or a spare flag routed by SRU2), selects by FLAG6 / 7 / 9 exactly as in 2.2; pins back to inputs at the end | lowest: no SPI register is ever written (check 7 stays as it is), no DMA, no SPIFLG; the flash sees clock edges only with its select high. A wrong byte can only reach a converter | slow (register writes per edge), fine for about 40 bytes and an occasional attenuator byte; a pin-enable window on wires the FPGA also drives in route 1, so it must be tied to route 2 |
| B. SPI master enabled only inside one audited routine | ICOM's byte mode (SPICTL 0x5205, SPIBAUD 10), SPIEN cleared on exit | higher: the peripheral that can talk to the flash is live; SPIFLG, DMA and the mode-fault input (SPI_DS_I = DPI_P04 = RBT_CS_IF) become reachable by a bug; check 7 has to be weakened to "only inside the routine" | least code, real SPI timing |
| C. One-shot stage | a tiny first program does the writes, then the receiver is loaded (the parts keep their registers while the rails stay up); for experiments: let ICOM's program do it (warm start, section 4) | the receiver itself has no path to the bus at all; the stage carries the risk of A or B but is a few dozen instructions that can be reviewed line by line | needs a second stream and a second DRESD cycle from firmware-main; the run-time attenuator cannot be served this way |

**Recommendation.** Do nothing on the bus until measurement 4 shows what reception lacks. If something
is needed, implement **A**, starting with the attenuator byte (the one item ICOM changes at run time),
then the ADC list as a table of ICOM's exact words; keep "the SPI peripheral is never enabled" as a rule
and extend `pincheck.py` with "DPI_P01 / P03 driven only inside `conv_write`, FLAG8 high and driven
during it". Use C (warm start after ICOM's program) for the first on-radio receive test. B only if A
fails on timing.

## 7. What must be measured on the real radio

1. **ICOM's bus at power-on** (stock firmware). Logic analyser, 8 channels, >= 25 MS/s, on R233 / R234
   (RBT_DO_IF, RBT_CK_IF at the DSP side), RBT_CS_IF, SCS_ATT (R215), SCS_DAC, SCS_ADC, HSK1, DRESD;
   capture from power-on to the first received audio, then a PTT and a strong-signal sweep. Confirms
   the table of 2.2, the clock rate, and the attenuator law.
2. **Who drives RBT_CS_IF.** Oscilloscope on the net plus a 10 k resistor switched to ground and to 3.3 V,
   (a) DSP held in reset, route 1; (b) during the stream; (c) our program running, route 1 and route 2.
   A level that does not move with the 10 k is driven; one that moves is pull-ups only.
3. **The parts.** Markings of IC401, IC471 and the attenuator (shield off), supply and mode-pin
   levels; then the right data sheets (and the AD9266 / AD9706 ones if the hypothesis holds).
4. **Reception without set-up.** Our program, cold start (power cycle, so that no ICOM setting
   survives), no SPI: is there data on DFR_RXIF (S-meter with a signal generator, -73 dBm at the
   antenna)? Then the same after a warm start behind ICOM's program. The difference is what the
   converters need.
5. **SCS_ADC behind the FPGA.** Scope at the ADC's select pin while ICOM's program starts: does the FPGA
   pass SCS_ADC through?
6. **Levels in reset.** TXFS, RXTHRUS, SCS_DAC, SCS_ADC (DATA balls: internal pull-ups, so both switch
   control lines read high in reset [D DS table 11 p.16]) and SCS_ATT, AFOS, PDN (ADDR balls) with DRESD low and
   during the stream.

## 8. Data sheets: decode of ICOM's words and verdict

Written 2026-12-07 (package "ds"). Nothing measured; nothing here was taken from memory. Tags as in the
head of this file. Documents (all in `docs/datasheets/`, text copies `*.txt` beside the PDFs, made with
`pdftotext -layout` in a container without network):
**AD9266** = AD9266 data sheet Rev. B (32 pages); **AN-877** = application note AN-877 Rev. A (20 pages);
**AD970x-G** = AD9704/AD9705/AD9706/AD9707 data sheet Rev. G (43 numbered pages);
**AD970x-D** = the same, Rev. D (42 pages); **AD9269** = AD9269 data sheet Rev. B (40 pages);
**NJG** = NJG1650HB6 data sheet Ver. 2013-05-09; **AK** = AK4951 data sheet 014004561-E-00 (2014/08, first 30 pages only).

**Verdict.**
1. **ADC = AD9266: the hypothesis fits completely.** All 11 addresses ICOM writes exist in the AD9266 map,
   the set is exactly "every program register of Table 16 except the four user-pattern bytes", every value
   is legal, register 0x101 exists (USR2), and 0xFF = 01 is the transfer command the shadowed registers
   0x08..0x18 need [D AD9266 p.27-30]. 8 of the 11 values equal the power-up default; **three differ: 0x14
   (1.8 V CMOS, twos complement), 0x15 (drive strength), 0x101 (GCLK detector off, SDIO pull-down off).**
2. **DAC = AD9704/05/06/07 family: fits completely** (one-byte instruction, registers 0x00 and 0x02 exist,
   01 = run with external reference, 0F = everything powered down, 02 = 00 is the default) [D AD970x-G p.31-34].
   Which of the four (8 / 10 / 12 / 14 bit) cannot be told from the words. DACTLS fits pin 17 PIN/SPI/RESET.
3. **Without any write** the ADC is *not* guaranteed to deliver what the FPGA expects: until its CSB has
   been low once it is in pin mode, where the SPI clock pin selects the data format and the SPI data pin
   is the power-down input [D AD9266 p.22, p.26; AN-877 p.7]. Reception can work only if those two pins
   happen to sit at "clock high, data low"; otherwise the format word 0x14 is the one write that is
   needed. The DAC is awake by default and needs no write for reception.

The fit proves that the address map and the values are consistent with these parts, not that these parts
are fitted: the chip-ID register is never read by ICOM's program [I, as far as known], see 8.5.

### 8.1 Provenance of the downloads

All fetched 2026-12-07 between 22:07 and 22:14 UTC with a throw-away `curlimages/curl` container, generic
user agent, no referer. analog.com itself was not reachable (list at the end); the files are distributor /
archive mirrors. "Unmodified" below means: PDF title and producer are the manufacturer's, page count and
revision footer complete, no distributor cover page - it is not a byte comparison with analog.com.

| File (`docs/datasheets/`) | Size | SHA-256 | Revision, pages | URL | Remarks |
|---|---|---|---|---|---|
| `ad9266.pdf` | 1048609 | `d443d895ad9d1a9e85299803aa248884706a68c4a70b1437fe742b1638972acf` | Rev. B, 32 of 32 | `https://media.pneda.com/datasheetfiles/ad9266bcpzrl7-80.pdf` | title "AD9266 (Rev. B)", Adobe PDF Library 11.0, created 2016-03-08; unmodified |
| `an-877_revA.pdf` | 1646422 | `fbb152b2c33114505a77a2b0ff36cbe2d1dc16bcf0a5be09e6e5b3f01b241b12` | Rev. A, 20 of 20 | `https://file.elecfans.com/web1/M00/57/62/pIYBAFtGiOmAU-taABkfVjB4i7I224.pdf` | Acrobat Distiller, created 2007-04-20. A Rev. B exists (not obtained) |
| `ad9704_9705_9706_9707_revG.pdf` | 2948657 | `e563ac191d9edcba2f31754cffce650dbbd392cb8977729ef8e95671f66a1c1a` | Rev. G (7/2023), 43 numbered pages (44 in the file) | `https://atta.szlcsc.com/upload/public/pdf/source/20241025/BE78FB86F35101D63C24471B5A58887B.pdf` | title "(Rev.G)"; producer iTextSharp (re-saved by the mirror) |
| `ad9704_9705_9706_9707_revD.pdf` | 1300674 | `e93871936b7e715c8b993446899542eef15657c15c6c677c250f4f57280fe18f` | Rev. D, 42 of 42 | `https://static.chipdip.ru/lib/009/DOC013009086.pdf` | Adobe PDF Library 11.0, created 2017-11-28; unmodified. Same register map as Rev. G |
| `ad9269.pdf` | 1206949 | `ddcc9e62fc9321537e64e2b2dae2775d258f10aaf43c61931571deee4e9c5182` | Rev. B, 40 of 40 | `https://static.chipdip.ru/lib/332/DOC038332395.pdf` | dual 16-bit sibling, for comparison only (8.5); damaged xref table, text extracts |
| `ad9643.pdf` | 1699648 | `9bddfcfb59f9c2563068a90b1b2da83ceca40a29534968fd77739dcfd63814ed` | Rev. A, 36 | `https://www.farnell.com/datasheets/1383780.pdf` | a search result that claimed to be the AD9649 and is the AD9643; kept only as a counter-example (8.5) |
| `njg1650hb6.pdf` | 366274 | `6a83b641b0e0cd8bf7c13a1a68fb087cd12e3d944a50e0f1ea810c3f0cb1ec9e` | Ver. 2013-05-09, 9 pages | `https://www.endrich.com/Datenbl%C3%A4tter/Aktive%20Komponenten/NJG1650HB6_E.pdf` | title "NJG1650HB6 Datasheet(E)" |
| `ak4951.pdf` | 644851 | `40b8a46376007e2bd3f939678ae1efbc0ed978603e3e04340b85f6c188a875cb` | 014004561-E-00, 2014/08, **pages 1-30 only** | `https://mm.digikey.com/Volume0/opasdata/d220001/medias/docus/495/AK4951_Aug2014.pdf` | truncated copy with an archive-site title; the reset sequence chapter is not in it |

### 8.2 ADC: framing

| Item | Data sheet | ICOM [I, section 2] | Fits |
|---|---|---|---|
| Instruction | 16 bits, MSB first by default: R/W, W1, W0, A12..A0; then data in 8-bit words [D AD9266 p.25 Fig. 54; AN-877 p.5] | 24 bits MSB first, "16-bit register + 8-bit data" | yes |
| Upper address bits | bit 15 R/W: 0 = write. Bits 14..13 W1:W0: number of data bytes minus 1, 00 = one byte [D AN-877 p.5] | always 000 in bits 15..13: write, one byte | yes |
| Address 0x101 | 13-bit address; "AD9266-specific customer SPI control register (Address 0x101)" [D AD9266 p.27, p.29] | `010101` = address 0x101, data 01 | yes |
| Clock edge | data registered on the rising edge of SCLK; tDS / tDH 2 ns, period >= 40 ns [D AD9266 p.8 table 5; AN-877 p.3] | clock idles low, first (rising) edge samples (SPICTL 0x5205) | yes |
| Select | CSB low gates the cycle; it may stay low for the three bytes [D AD9266 p.25] | SCS_ADC low for 3 bytes | yes |
| Transfer | 0x08..0x18 are shadowed: no effect until 0xFF = 01; the bit clears itself [D AD9266 p.27] | every group ends with `00FF01` | yes |

### 8.3 ADC: the twelve words against AD9266 Table 16 [D AD9266 p.28-30]

| Word | Register | Fields | ICOM's value means | Default | Differs |
|---|---|---|---|---|---|
| `000800` | 0x08 Modes | 7: pin 23 mode input enable; 6..5: pin 23 function; 1..0: 00 run, 01 full power-down, 10 standby, 11 digital reset | chip run, pin 23 not a mode input | 0x00 | no |
| `000801` (receive off) | 0x08 | as above | **full power-down** (reference, bias, clock off; outputs high impedance; wake-up 350 us typ. [D p.7, p.22]) | 0x00 | yes |
| `000901` | 0x09 Clock | 0: duty cycle stabilizer | stabilizer on | 0x01 | no |
| `000B00` | 0x0B Clock divide | 2..0: ratio minus 1 | divide by 1 | 0x00 | no |
| `000D00` | 0x0D Test mode | 7..6 user test mode, 5 / 4 reset PN, 3..0 output test mode | test off, normal data | 0x00 | no |
| `001000` | 0x10 Offset adjust | 7..0 offset in LSB, twos complement | 0 | 0x00 | no |
| `001481` | 0x14 Output mode | 7..6: 00 = 3.3 V CMOS, 10 = 1.8 V CMOS; 4: output disable; 2: output invert; 1..0: 00 offset binary, 01 twos complement, 10 gray, 11 offset binary | **1.8 V CMOS, outputs on, not inverted, twos complement** | 0x00 = 3.3 V CMOS, offset binary | **yes** |
| `001500` | 0x15 Output adjust | 7..6: 3.3 V DCO drive; 5..4: 1.8 V DCO drive; 3..2: 3.3 V data drive; 1..0: 1.8 V data drive; 00 = 1 stripe .. 11 = 4 stripes | **all four at 1 stripe (weakest)** | 0x22 = 1.8 V DCO and 1.8 V data at 3 stripes, the 3.3 V ones at 1 | **yes** |
| `001600` | 0x16 Output phase | 7: DCO polarity; 2..0: input clock phase (divider) | DCO normal, no delay | 0x00 | no |
| `001700` | 0x17 Output delay | 7: enable DCO delay; 5: enable data delay; 2..0: 0.56 ns steps | no delay | 0x00 | no |
| `002A01` | 0x2A OR/MODE select | 0: 0 = pin 23 is MODE (input), 1 = OR (out-of-range output) | pin 23 = OR output | 0x01 | no |
| `010101` | 0x101 USR2 | 3: enable GCLK detect; 2: run GCLK; 0: disable SDIO pull-down | **GCLK detector off, GCLK not running, 30 k pull-down on SDIO off** | 0x08 = detector on, pull-down on | **yes** |
| `00FF01` | 0xFF Transfer | 0: transfer, self-clearing | load the shadowed registers | 0x00 | (command) |

Not written by ICOM: 0x00 (SPI configuration; so MSB first and no soft reset), 0x19..0x1C (user patterns).
Never read: 0x01 chip ID (AD9266 = 0x78), 0x02 speed grade (bits 6..4: 000 = 20, 001 = 40, 010 = 65,
011 = 80 MSPS) [D p.28]. No word addresses a location the data sheet marks as open or omits (0x13, 0x18
are not in the map and ICOM skips exactly these). Remark on 0x101: the detector is for encode rates below
about 5 MSPS [D p.30]; switching the pull-down off is what the data sheet offers for a shared SPI bus
[D p.30] - consistent with RBT_DO_IF being shared with the flash and the FPGA [C section 1].

The part itself, for the FPGA side: 32-lead LFCSP [D p.1, p.10] (the brief's "32-pin" IC471); 16 bits on
8 pins D1_D0 .. D15_D14 plus DCO, "interleaved", valid on the rising and the falling edge of DCO, pipeline
8 cycles [D p.3, p.10, p.23]; CSB pin 4 (30 k pull-up), SCLK/DFS pin 5 and SDIO/PDWN pin 6 (30 k
pull-downs), MODE/OR pin 23 [D p.6, p.10].

### 8.4 DAC: framing and the words [D AD970x-G p.12-15, p.31-34, p.39; identical in AD970x-D p.30-33]

| Item | Data sheet | ICOM [I] | Fits |
|---|---|---|---|
| Instruction | **one byte**: bit 7 R/W (0 = write), bits 6..5 N1:N0 (00 = 1 data byte), bits 4..0 address A4..A0; MSB first by default; data registered on the rising SCLK edge; SCLK <= 20 MHz; CSB low for the whole cycle [D G p.31-32, tables 13, 14] | 16 bits: 8-bit "register" + 8-bit data, SCS_DAC low for both | yes: 0x00 and 0x02 are write, one byte, address 0 / 2 |
| Two-byte instruction | only if LNGINS (0x00 bit 4) is set [D G p.34] | never set | yes |

| Word | Register | Fields | ICOM's value means | Default | Differs |
|---|---|---|---|---|---|
| `0001` (init, transmit on) | 0x00 SPI CTL | 7 SDIODIR (1 = SDIO bidirectional), 6 DATADIR (0 = MSB first), 5 SWRST, 4 LNGINS, 3 PDN (output current and band gap off), 2 Sleep (output current off), 1 CLKOFF (clock off), 0 EXREF (1 = external reference) | SDIO input only, MSB first, **everything running, external reference** | 0x80 = SDIO bidirectional, running, internal reference | **yes** (bits 7 and 0) |
| `000F` (transmit off) | 0x00 | as above | **PDN + Sleep + CLKOFF, external reference**: all three power-down functions of table 26 [D G p.39] | 0x80 | yes |
| `0200` | 0x02 Data | 7 DATAFMT (0 = unsigned binary, 1 = twos complement), 4 DCLKPOL, 3 DESKEW, 2 CLKDIFF (0 = single-ended clock), 0 CALCLK | unsigned binary input, deskew off, single-ended clock, no calibration clock | 0x00 | no |

So the FPGA feeds the DAC **unsigned (offset) binary**, while the ADC delivers twos complement.
EXREF = 1: a reference is applied to REFIO from outside, the internal band gap is powered down ("for
power saving", REFIO input impedance then 1 MOhm) [D G p.35-36 table 24; D p.34]. Rev. D adds a reason one
might avoid the internal reference: it "may on occasion power up in a state that leaves the DAC output
nonfunctional" [D AD970x-D p.34] - whether the board has an external reference is a schematic question
(blanked sheet), open.

**DACTLS.** The family has exactly one control pin beside the three SPI pins: **pin 17 PIN/SPI/RESET**:
high = pin mode, low = SPI mode, a high pulse >= 50 ns resets the SPI registers and the port's state
[D G p.12-15 pin tables, p.31]. A static low DACTLS [I `127698`] = SPI mode: fits. In pin mode the three
SPI pins would be CMODE (clock type), MODE (data format) and **SLEEP** (= the CSB pin, high = power-down)
[D G p.33 table 15]. The data sheet demands the reset pulse "once ... after applying power" so "that all
the control register bits are set to default" [D G p.31, p.42]; ICOM's program never raises DACTLS [I], so
either something else on the board pulses it (the ball's level while the DSP is in reset, section 7 item
6 [G]) or ICOM relies on writing 0x00 and 0x02 itself - which are exactly the two registers it writes.
The other three (calibration: 0x0E, 0x0F, 0x10 / 0x11) stay unwritten.

### 8.5 Alternatives with the same map

| Part | Source | ICOM's words there | Distinguished by |
|---|---|---|---|
| AD9266 (16 bit, single, 32-lead) | AD9266 p.28-30 | all exist, all legal; 8 of 11 are defaults | chip ID 0x01 = **0x78** |
| AD9649 / AD9629 / AD9609 (14 / 12 / 10 bit) | named as pin compatible in AD9266 p.1; **their data sheets were not obtained** | not checked. [G] same package and probably the same map | chip ID (values not read by us), the unused low data bits |
| AD9269 (16 bit, dual, 64-lead) | AD9269 p.31-33 | all addresses exist, but it has more (0x05 channel index, 0x0E, 0x100, 0x110.. QEC) that ICOM never writes; defaults differ: 0x08 = 0x80, 0x09 = 0x00, 0x101 = 0x88 (bit 7 = OEB pin enable) | chip ID **0x75**; 64 leads - not a 32-pin part |
| AD9643 (dual, LVDS) | AD9643 p.32-34 | **contradicted**: no 0x2A, no 0x101; 0x14 default 0x05, 0x15 is an LVDS current | - |
| DAC: AD9704 / 05 / 06 / 07 | AD970x-G p.34 | identical map for all four; version register 0x0D reads 0x0D for the family | only by the number of data pins used (DB13..DB0) - a board question |

**2026-12-08: settled by the owner.** The owner confirms from a photo of the board that the RX ADC is an
**AD9266** [O = owner observation]; the TX DAC was read from the board by the owner earlier as **AD9706BCP**
(recorded in fpga/SPEC.md section 1, "TX DAC"); its marking, as the owner gave it verbatim on 2026-12-08:
**"TxDAC 97068"** (read as AD9706 by us). The rows above are facts about the fitted parts, not a
hypothesis; the pin-family discussion below is kept only as the record of what the code alone shows.

The code alone therefore gives "a single-channel member of the AD9266 pin family" and "an AD970x"; 16 bit
and 12 bit (the older notes' AD9706) remain [G] until the markings are read (section 7 item 3). A read of
ADC register 0x01 (and 0x02 for the speed grade) would settle the ADC without opening the radio, but it
needs the SPI read path (SDIO turns around on the same wire; RBT_DI_IF is a separate net [C]) - not
something our programs do.

### 8.6 What the power-up defaults give without any write

**ADC, cold (its CSB has not been low since its supply came up) = pin mode.**

| Statement | Basis |
|---|---|
| At power-up the part is in pin control mode as long as CSB is high; SCLK and SDIO are then *static control inputs*. The first select (CSB low plus 9 clocks) switches to SPI mode for good; only a power cycle returns to pin mode | AN-877 p.3, p.7; AD9266 p.26 |
| In pin mode SCLK/DFS: low = offset binary (default by the 30 k pull-down), high = twos complement | AD9266 p.10, p.22 table 11, p.26 table 14 |
| In pin mode SDIO/PDWN: low = normal operation (default by the pull-down), high = "outputs disabled" (table 11) / "chip power-down mode" (table 14; output drivers high impedance) | AD9266 p.22, p.26 |
| Everything else is at the register defaults: running, stabilizer on, divide by 1, no test pattern, DCO not inverted and not delayed, pin 23 = OR output, "3.3 V CMOS" driver setting | AD9266 p.28-29 |
| Logic thresholds of these pins: low <= 0.8 V, high >= 1.2 V; they must not exceed DRVDD | AD9266 p.6, p.22 |

Consequences for our receive-only program (no byte sent, RBT_DO_IF and RBT_CK_IF not driven by the DSP):
- **Is the ADC running?** Yes if its SDIO/PDWN pin is low. Whether it is depends on what holds
  RBT_DO_IF: the ADC pulls down with 30 k [D], the DSP's undriven DPI pin pulls up with 26..63 k [D DS
  table 11], the FPGA and the flash are on the same net [C]. With only the two resistors the pin would
  sit at 3.3 V x 30 / (30 + 26..63) = 1.06..1.77 V, i.e. between "undefined" and "high" = **possibly
  powered down** [G: assumes the ADC pins are wired straight to RBT_DO_IF / RBT_CK_IF at 3.3 V; the
  blanked sheet may hide a buffer, a level shifter or the FPGA in between - AD9266 p.26 itself recommends
  buffers on a shared bus].
- **Output format.** ICOM's 0x14 selects twos complement. In pin mode the format is the level of the
  clock pin: high = twos complement (as ICOM), low = offset binary. Offset binary read as twos complement
  has the top bit inverted: every sample is off by half the range with the sign of the input, i.e. a
  full-scale square wave following the sign of the signal - the FPGA's receiver would see a permanently
  overdriven input. This is the one setting of ICOM's that matters for an FPGA that expects ICOM's data.
- **Data clock.** DCO polarity, delay and divider are the defaults in ICOM's list too: no difference.
- **Driver setting.** ICOM: 1.8 V CMOS with 1 stripe; default: 3.3 V CMOS with 1 stripe (the 3-stripe
  defaults belong to the 1.8 V fields). What the "3.3 V" setting does on a 1.8 V DRVDD is not stated in
  the data sheet; edge rate / timing margin towards the FPGA may differ. DRVDD of the board unknown [G].
- **0x101.** Default leaves the SDIO pull-down on (30 k load on the bus data wire, pulling it low - good
  for "not powered down" in pin mode) and the GCLK detector on (irrelevant above 5 MSPS).

**ADC, warm (ICOM's program ran since power-on, converter rails stayed up).** The part is in SPI mode and
ignores the pin levels [D AN-877 p.7]; the registers keep ICOM's values "as long as power is applied"
[D AN-877 p.9]. Format, drive and 0x101 are then ICOM's. **But 0x08 holds what ICOM wrote last:** 00 after
"receive on", **01 = full power-down** if ICOM's program was stopped with reception off or while
transmitting [I section 2.2 row 3]. The warm-start test of section 4 must therefore start from ICOM in
receive.

**DAC.** In SPI mode (DACTLS low) register 0x00 defaults to 0x80: PDN, Sleep, CLKOFF all 0 = **powered up
and converting**, internal reference on; register 0x02 = 0x00 = the same input format and clock mode
ICOM writes [D AD970x-G p.34]. So with no write the DAC is awake during reception (ICOM puts it fully to
sleep with 0F), drawing its normal supply current instead of microamperes [D G p.6, p.8: sleep 0.3..0.4 mA,
power-down 0.7..7.5 uA], and its output follows whatever the FPGA puts on its data pins. Whether that
disturbs reception is a board question (TXFS path) [G: no]. The defaults are guaranteed only after the
pin-17 pulse (8.4). For transmission the only difference to ICOM would be the reference (internal instead
of external; an external one can directly override the internal one [D G p.35-36]).

**Answer to section 4.** "Can reception work with no SPI write at all": *only by luck of two pin levels*
on a cold start (clock wire high AND data wire low at the ADC), and reliably on a warm start behind
ICOM's receive state. The minimum that makes a cold start deterministic is one ADC group: `001481`,
`00FF01` (it also moves the part to SPI mode, which removes the dependence on the pin levels and leaves
0x08 at its default "run"); ICOM's full list adds 0x15 and 0x101. Sent in ICOM's order the first word is
`000800`, which is harmless. This revises the rows "ADC power word" (default **is** run in SPI mode; in pin
mode the SDIO level decides) and "the other ten ADC words" (only 0x14, 0x15, 0x101 differ) of the table
in section 4, and item 4 of section 7 now has a prediction to test.

### 8.7 NJG1650HB6 (IC441 / IC442) and AK4951

- NJG1650HB6: SP3T, pins 1 VCTL3, 2 P3, 4 P2, 5 VCTL2, 6 P1, 7 VCTL1, 8 PC. Truth table: **one control
  high selects one path** - VCTL1 high (others low) = PC-P1, VCTL2 high = PC-P2, VCTL3 high = PC-P3; no
  other combination is defined (all low, two high). High = 2.0..5.0 V (2.7 V typ.), low = -0.2..+0.2 V;
  switching time 150 ns typ., 500 ns max. [D NJG p.1, p.2]. ICOM's two states (RXATTS low / RXTHRUS high
  and the reverse, TXFS low in both [I `12d0be`]) are one-hot only if TXFS's switch control is handled
  elsewhere; with the DSP in reset RXTHRUS and TXFS both read high through the pull-ups (section 7 item
  6) = two controls high = an undefined state of the switch [D + C; which VCTL pin each net reaches was
  not re-read on p82 here].
- AK4951: the obtained copy ends at page 30. It gives the reset pulse only: PDN low >= 200 ns is
  accepted as a reset, <= 50 ns is rejected (tAPD / tRPD, note 33) and VCOM rise 0.6 ms typ., 2.0 ms max.
  after power-up of the analog blocks (note 35) [D AK p.22]. **A wait between PDN high and the first
  command is not specified on pages 1-30**; the chapter cited in `docs/ref/ak4951.md` (p.36, p.78: the
  first, unacknowledged dummy command) is beyond this copy and was not re-checked.

### 8.8 Still unverified

- That IC471 / IC401 really are these parts (markings; or a read of ADC register 0x01). 16 bit versus the
  pin-compatible AD9649 / AD9629 / AD9609, and which AD970x: open. Their data sheets were not obtained.
- How SCS_ADC, RBT_CK_IF and RBT_DO_IF reach the ADC pins (straight, through the FPGA, buffered, level
  shifted) and therefore the pin-mode levels on a cold start; DRVDD of the ADC; the supply of the DAC.
- Whether PIN/SPI/RESET (DACTLS) ever sees the required high pulse; whether REFIO has an external source.
- The meaning of the "3.3 V CMOS" output setting on a 1.8 V driver supply (not in the data sheet).
- AN-877 Rev. B and the original analog.com files (byte identity of the mirrors); the full AK4951 sheet.
- SPIBAUD 10 as a bit rate against the limits (ADC period >= 40 ns, DAC SCLK <= 20 MHz): not derived.

URLs that failed: `https://www.analog.com/media/en/technical-documentation/data-sheets/AD9266.pdf`,
`.../AD9704_9705_9706_9707.pdf`, `.../application-notes/AN-877.pdf` (with `--http1.1`: 0 bytes within
120 s, with retries); the same three paths on `www-cce.cldnet.analog.com` and AN-877 on
`wcm-cce.cldnet.analog.com` (connection timed out); `docs.rs-online.com/7270/0900766b810d9022.pdf` (403);
`www.mouser.com/datasheet/2/609/AD9266-1502396.pdf`, `datasheet.lcsc.com/.../C730052.pdf`,
`wmsc.lcsc.com/.../C730052.pdf` (HTML pages); `datasheetspdf.com` (no DNS); alldatasheet and
`datasheet.octopart.com` (403); `datasheet.chipsmall.com/AD9266-20EBZ/392530.pdf` (a PDF with a
distributor cover page that stops at page 24 of 32, without the memory map: deleted).

## 9. Option A as implemented: `src/conv.inc` (compiled in, DISABLED by default)

Written 2026-12-07, simulation only (the standalone runner, `tools/pincheck.py` group `conv`, `check.sh` step 9).
Nothing here was run on a radio. Tags as above. HWR = ADSP-214xx hardware reference rev 1.1.

### 9.1 Switch

`CONV_ENABLE` is a constant of the variant top file (`build.sh`): 0 in `dsp_rx` and `dsp_trx`, 1 in `dsp_conv` and
`dsp_trxconv` (the latter = `dsp_trx` + `dsp_conv`, only there to test the transmit words). sasm has no conditional
assembly, so the code is in every image; **every entry point (`conv_init`, `conv_tick`, `conv_cmd`, `conv_att`,
`conv_leave`) tests the constant first and returns**. `conv_tick` costs 3 instructions with CONV_ENABLE = 0
(`R0 = CONV_ENABLE; COMP; IF EQ RTS`; it was 1, `RTS`). Capability bit 3 of the extension query (`FE 4F vv cc`) already
reports the constant.

### 9.2 What goes on the wires

* **Data / clock without the SPI peripheral.** DPI_P01 (RBT_DO_IF) and DPI_P03 (RBT_CK_IF) are driven by writing
  `SRU2_PIN0` (source of the pin: field 0 = group B code 0 LOW or 1 HIGH, [D HWR table A-113, p. A-213..A-215]; P01 is the
  6-bit field at bit 0, P03 the one at bit 12, fig. A-125 p. A-216) and `SRU2_PBEN0` (pin enable: group C code 0 LOW =
  input, 1 HIGH = driven, [D HWR table A-114, p. A-218..A-219; fig. A-128 p. A-220]). Only the values 0, 1, 0x1000, 0x1001 are ever
  written; the fields of P02, P04, P05 stay 0. SPICTL (except the 0 of `board_init`), SPIFLG, SPIBAUD, TXSPI, SPIDMAC,
  the SPIB registers, any other SRU / SRU2 register are never named in the file (audited by `pincheck.py`).
* **Selects** by single `BIT SET / CLR FLAGS` instructions, as ICOM [I]: SCS_ADC = FLAG7 (value bit 0x4000; low `12d10a`,
  high `12cba6`), SCS_DAC = FLAG6 (0x1000; `12d2e3`, `12cb9b`), SCS_ATT = FLAG9 (0x40000; strobe high `12cbb1`, low `12d0ac`).
  FLAG8 (0x10000 / 0x20000) is never written, only read back.
* **Mode**: clock idles low, data changes only while the clock is low, sampled on the rising edge, MSB first
  (CPHASE 0, CLKPL 0, [I `12cef5`: SPICTL 0x5205; D HWR A-223..A-225 via 2.1]). Three register writes per bit: data (clock low),
  clock high, clock low. Data and clock never change in one write.
* **Word by word** (8 bits per 48 kHz frame, the byte size ICOM uses): open (sources LOW, then enables HIGH, select low,
  wait) -> bytes -> close (wait, select high / strobe, pins back to inputs: enables LOW first, then sources LOW). Pins are
  driven from the opening to the end of one word only; between words they are inputs again.

### 9.3 What is sent (checked against `r1_306.lst` by hand, and bit for bit against the waveform by the test)

| When | Sent | ICOM [I] |
|---|---|---|
| first state "route 2" (word 02 bits 5..4 = 2) and FLAG8 ok | attenuator byte `00` (8 clocks, no select low), then SCS_ATT high, low | `12d0be`, v = 0 (`124ef4`); byte `12cef5` |
| then | 12 "ADC" words 24 bits, SCS_ADC low around each: `000800 000901 000B00 000D00 001000 001481 001500 001600 001700 002A01 010101 00FF01` | list `12d195`..`12d21d` (R4 = 0x800, 0x901, 0xb00, 0xd00, 0x1000, 0x1481, 0x1500, 0x1600, 0x1700, 0x2a01, 0x10101, 0xff01), word routine `12d11c` (3 bytes MSB first, 32-pass wait, select high) |
| then | 2 "DAC" words 16 bits, SCS_DAC low: `0001`, `0200` | `12d34c` (R4 = M6 = 1, 0x200), word routine `12d2f5` |
| word 00 bit 22 differs from the state last sent | on: `000800`, `00FF01`; off: `000801`, `00FF01` (SCS_ADC) | `12d292` / `12d241`, called from `126353` / `126360` |
| word 00 bit 23 differs, **only if TX_ENABLE = 1** | on: `0001`; off: `000F` (SCS_DAC) | `12d3e3` / `12d39c`, from `12631e` / `12632c` |
| `conv_att` (R4 = v, 0..315; nobody calls it yet) | byte `v` if v < 60, else `v - 60`, strobe; v < 60: RXATTS (FLAG10 0x100000) low, RXTHRUS (FLAG5 0x400) high; v >= 60: RXATTS high, RXTHRUS low | `12d0c5`..`12d0e6` verified in the listing (0x3c compare, `BIT CLR 0x100000` / `SET 0x400`, `SET 0x100000` / `CLR 0x400`). TXFS, which ICOM also clears there, is NOT touched by us |

Not done (as asked): the three flash tag reads, any flash opcode, SPI set-up, HSK1. ICOM's order "flash tags, ADC, DAC, then HSK1
high (`126453`)" is only kept for ADC / DAC.
Differences to ICOM that are on purpose: (1) jobs are **level-based**: the tick compares word 00 bit 22 / 23 with the state
last sent, so a fast off/on pair collapses to "nothing" (ICOM, event-based, would send both); (2) the "last state" starts at 0
(`0xB2CAD / AE` presumably 0 in ICOM [G]), so a first word 00 with bit 22 set sends the ADC-on words once after the list
(identical to the first and last words of the list); (3) an aborted init restarts from its first word at the next route-2 state.

### 9.4 Guards

1. `CONV_ENABLE = 0`: every entry returns after the constant test.
2. A job starts, and a running job continues (checked at the start of every frame it is active), only if the CPU's last word 02
   (`CMDTAB[2]`) has bits 5..4 = 2 **and** the FLAGS register reads back FLAG8 with output enable (bit 17) and value (bit 16) set.
   Otherwise: error code in `CV_ERR` (1 FLAG8, 2 route), selects ADC / DAC raised, pins released, job dropped.
   A word 02 that leaves route 2 is handled even earlier: `rbt_cs` (board.inc) calls `conv_leave` **before** it releases FLAG8, so the
   pins are released while FLAG8 is still driven high.
3. DPI_P01 / P03: driven only in `cv_pins_on` .. `cv_pins_off`, which only the jobs and the abort run; clock low at every enable,
   release and tick end; inputs after every word.
4. Only the constants listed in 9.2 are written; the SPI peripheral is never enabled; DPI_P02 / P04 never driven; FLAG8 never written.
5. Status words (DM, read with `--dw b7000:12`): `0xB7000` STATE (0 idle, 1 job open), `+1` ERR (sticky; 1 FLAG8, 2 route left,
   3 bad `conv_att` value), `+2` words sent, `+3` init done, `+4` receive state sent, `+5` transmit state sent, `+6` / `+7`
   attenuator queued / value, `+8..+17` job state, table at `0xB7040`.

### 9.5 Cost

One tick sends at most 8 bits and one word closes within it: init list (1 + 12 x 3 + 2 x 2 = 41 ticks) = 41 frames = 0.85 ms
at 48 kHz, plus 6 frames for "receive on". Measured in the runner (core cycles = instructions of the model):
longest tick 1543 cycles from first to last pin write (mean 1190), on top of the receive chain's 374 instructions per frame
(limit of the frame: 5120). Idle, sequence finished, route 2: **+6 instructions per frame** over `dsp_rx`
(a `CV_DIRTY` flag set by `conv_cmd` / `conv_att` / the end of a job lets the idle tick return after 9 instructions);
CONV_ENABLE = 0: +2 (3 instead of 1).
Bit timing in the model: clock high >= 44 cycles, clock low >= 95, data set-up >= 45, hold >= 50, select to first clock 100, last
clock to select 311, i.e. a 2.0 MHz clock (ICOM: SPIBAUD 10 = PCLK / (4 x 10) [D HWR A-230 table A-117], PCLK = CCLK / 2 [D HWR p. 5-2]
= 3.07 MHz at 245.76 MHz, half period 40 cycles).

### 9.6 Tests (`tools/pincheck.py --group conv`, `check.sh` step 9 `pin_conv`; 69 PASS lines)

`--pinlog` (src/pin_hook.h) logs every FLAGS change and every write to SRU2_PIN0 / SRU2_PBEN0 with cycle and pc; the waveform
(P01, P03, selects, FLAG8) is rebuilt from that and decoded independently of the program. Numbers = PASS lines.
(a) words decoded from the wires equal ICOM's list in order (normal CPU sequence: 17 transfers; receive off / on: 21; TX build: 19; 1 strobe);
(b) FLAG8 never low, value bit never cleared (from board_init's first write), driven high at every clock edge (752 in the normal run) and
whenever a pin is driven, in every run; (c) all 1196 SRU2 writes and all select changes come from pcs inside `conv_init..conv_end` (assembler
symbols), enables = releases, inputs at the end, first enable after the first route-2 word; (d) no word 02 at all (no CPU model): nothing;
`02000090` sent at 12 / 50 / 90 % of the init list (`--pincmd`, new): pins released within 20000 cycles, a prefix of ICOM's list
before it, no edge for > 100000 cycles, then the complete list again at the next route-2 word; one abort hit the middle of a word
(select raised, partial word dropped); FLAG8 not an output (rbt_cs patched out in a test copy): nothing starts, ERR = 1; FLAG8 lost after
5 words (fault injected in a test copy): abort at the next frame, ERR = 1; (e) `dsp_rx`, `dsp_trx`: exactly the 2 SRU2 writes of board_init,
no select low, no strobe, no pin driven, status words untouched, FLAG8 never low; (f) `check.sh` step 7 passes for `dsp_trx` and `dsp_conv`;
audit of the source text (no SPI / FLAG8 / other SRU register, FLAGS immediates one of 5 constants, no label named like a constant);
decoder self-test (10 synthetic cases: 2 clean, 8 injected faults all detected); 4 negative controls on broken copies of the routine
(wrong data bit, clock fall removed, FLAG8 cleared, pins never released) are caught; `conv_att(5, 70, 60, 59, 400)`; frame budget.

### 9.7 Still [G] (the code depends on these)

* **Bit timing against the unknown parts**: the AD9266 / AD9706 / attenuator data sheets are not available. Our clock (2.0 MHz, edges
  >= 44 cycles = 0.18 us apart in the model) is slower than ICOM's but unproven; real IOP-write-to-pin latency is not modelled. A 20 us gap
  (one frame) falls between the 8-bit chunks of a word with select low and clock low; ICOM's byte transfers also pause between bytes
  (SPISTAT polling), but for far less. Whether the parts tolerate it is open.
* **Level of the wires in route 1 and between words**: in our idle state P01 / P03 are inputs held by the internal pull-ups [D DS table 11
  p. 16 / 17] or by whatever the FPGA / CPU drives in route 1 [C, not traced: "bidirectional" symbols]. Releasing the clock after the last
  word makes it rise to the pull-up level (ICOM idles low): for ADC / DAC the select is already high; **after the attenuator byte there is no
  select, so that rise is one extra clock into the attenuator's shift register after the strobe** (harmless only if the next byte
  re-fills it completely).
* Whether the FPGA drives RBT_DO_IF / RBT_CK_IF in route 2 (contention); ICOM drives them in route 2 as we do.
* FLAGS read-back returns our output latch, not the pin level (it cannot see a driver outside the DSP).
* ICOM's "last state" values of word 00 bits 22 / 23 at start (assumed 0), whether ICOM's attenuator / ADC / DAC order matters to the
  parts, and that the converter set-up may run in parallel with our HSK1 handshake (ICOM raises HSK1 only after it).
* `conv_att` has no caller; its law (value from `DM(0xB283D)`, ICOM `125060`) is unknown.
  (Superseded: `conv_att` is called by `src/rxfeat.inc` xf_rfg, RF gain word 23 + ICOM's level loop; CONTRACT.md 9.2.)

## 10. Radio images A / B, re-verification with the fitted parts, read-back decision (2026-12-08, later)

Nothing here ran on a radio. The parts are facts now (owner, 8.5): ADC = AD9266, DAC = AD9706 ("TxDAC 97068").

**Images.** `out/ifdsp/radio/O705RX03A.LDR` = variant `dsp_rx` (CONV_ENABLE = 0, nothing on RBT_DO_IF / RBT_CK_IF);
`O705RX03B.LDR` = variant `dsp_conv`: the same sources, tables, kernel; the two generated top files differ in the one line
`.equ CONV_ENABLE` (checked by `cosim.py` group boot). B sends, bit-banged from `src/conv.inc` (section 9), in this order:
attenuator byte `00` + SCS_ATT strobe; the 12 ADC words of 8.3 with SCS_ADC (FLAG7) low around each; the DAC words `0001`,
`0200` with SCS_DAC (FLAG6) low; then ADC `000800 00FF01` when word 00 bit 22 is set. HSK1 rises after the list (ICOM's order).
At run time the RF gain / level loop goes to the attenuator (conv_att) instead of the digital fall-back. TX_ENABLE = 0 in both:
the DAC power words `0001` / `000F` of a transmit change are never sent. Differences to ICOM's moment, on purpose: ICOM sends the
attenuator byte 0 before HSK1 low (route 1, `128b7a`) and reads the flash tags before the ADC list; B sends the byte as the
first item in route 2 and never reads the flash. B never enables the SPI peripheral, never writes FLAG8, never drives P02 / P04.

**Writes re-verified against the data sheets** (8.3 / 8.4 stand, word for word): AD9266 Rev. B Table 16 p.28-29 and p.30 (0x101:
bit 3 GCLK detect, bit 2 run GCLK, bit 0 disable SDIO pull-down): 0x08 = 00 run (01 full power-down), 0x09 = 01 DCS on, 0x0B = 00
divide 1, 0x0D = 00 no test, 0x10 = 00 no offset, **0x14 = 81 1.8 V CMOS + twos complement**, **0x15 = 00 1 stripe**, 0x16 / 0x17 = 00,
0x2A = 01 pin 23 = OR, **0x101 = 01 GCLK detect off, pull-down off**, 0xFF = 01 transfer. AD970x Rev. G p.34 Tables 16-18, p.39
Table 26: 0x00 = 01 SDIO input only, MSB first, running, external reference (0F adds CLKOFF + Sleep + PDN); 0x02 = 00 unsigned
binary, no deskew, single-ended clock. (This closes CONTRACT.md 9.4 "AD97xx power-down register not re-read".)
**Bit timing**: AD9266 p.8 Table 5 gives minima only (tDS / tDH / tS / tH 2 ns, tCLK 40 ns, tHIGH / tLOW 10 ns); "CSB can be held
low indefinitely" (p.25), SCLK "may stall either high or low" (AN-877 p.3): our 20 us pause between 8-bit chunks with CSB low
and SCLK low is allowed, our edges (>= 44 core cycles = 0.18 us) meet every minimum. For the AD9706 the limit is SCLK <= 20 MHz (8.4).

**Read-back of 0x01 (chip ID 0x78) / 0x02 (grade): NOT implemented.** The protocol is known (instruction 0x8001 / 0x8002, SDIO
becomes an output <= 10 ns after the falling SCLK edge after A0, tEN_SDIO p.8; AN-877 p.3-4), and the DSP could read the pin
(DPI_PIN_STAT 0x1C31, HWR A-221). But the hand-over cannot be shown safe and the answer cannot be shown to be the ADC's:
(a) the RX ADC block of sheet 3/8 (p82) is blanked: the SDIO pin is not drawn, a one-way buffer or level shifter may sit in the
path (it would return FF, or fight); (b) SCS_ADC reaches the ADC only through the FPGA (p81 `790 660 320 90`, p83 ball C14);
(c) RBT_DO_IF / RBT_CK_IF also reach FPGA balls D9 / B4 through R526 / R538 with bidirectional symbols (p83 `500 505 140 100`,
`740 480 140 85`): that the FPGA releases D9 in route 2 is not provable; (d) ICOM's 0x14 = 1.8 V CMOS suggests DRVDD = 1.8 V: an
ADC high level would be below the DSP's VIH (2.0 V); (e) after 0x101 = 01 only the DSP pull-up holds the line, so a silent line
reads FF, and 00 / FF prove nothing. ICOM never reads [I]. The status of the start-up is reported instead by `7E 04` (below).
Remark to (d): B drives these nets exactly as ICOM's SPI does (3.3 V DSP outputs through R233 / R234); it adds no electrical
stress that ICOM's own program does not apply at every boot. A never drives them.

**Fixes of the review (2026-12-08).** (1) HSK1 with CONV_ENABLE = 1 no longer depends on the frame clock for ever: `hsk1_arm` starts the
core timer, `tmr_isr` counts 50 us ticks while HSK1 waits, `hsk1_chk` raises HSK1 after H1_TMO_TICKS = 10000 (0.5 s, firmware waits
2 s) with state 3; the list still goes out when the clock starts later (cosim group hsk1: HSK1 at 539 ms, `FE430310` then
`FE430358`). (2) `conv_att`'s job is held back while transmitting (cv_att_tx: CV_TXL or tx_sample's TXF set; pincheck conv
"conv_att during TX"). Query `7E 04 xx xx` -> `FE 43 hh cc`: hh = HSK1 state (0 not armed, 1 waiting, 2 normal, 3 timeout),
cc bits 2..0 CV_ERR, 3 init list done, 4 CONV_ENABLE, 5 receive state sent, 6 frame clock seen.
