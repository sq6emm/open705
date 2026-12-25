# OWN16: AD9266 set-up by our FPGA, and the transmit path (2026-12-09)

Built in simulation only: `fpga/sim/test_own16.py`, part of `sim/run_all.sh`. Not loaded on the
radio.

| Image | File | CRC-32 | Size | Notes |
|---|---|---|---|---|
| OWN16 | `out/fpga/ic705_fpga_f6434f05.rbf` | f6434f05 | 370 287 B | TX_EN = 0, normal operation; 20 918 LE (85 %), slack +0.256 ns |
| OWN16T | `out/fpga/ic705_fpga_T_102c39cc.rbf` | 102c39cc | 387 217 B | TX_EN = 1, DAC driven; 22 618 LE (92 %), slack +0.231 ns |

Both are VERSION 0x46440f08 (word 61 bit 27 tells them apart); pin check PASS for both. Full suite
passes: top 46, own16 11, duc 7, link 61, scope_wide 10, and the rest.

## 1. ADC set-up without ICOM priming (`rtl/adc_spi.v`)

**What has to be written.** ICOM's DSP 3.06 writes 14 words, captured by our FPGA in
`out/radio2/own12_adc_list_icomdsp.txt`:

    08=00 09=01 0B=00 0D=00 10=00 14=81 15=00 16=00 17=00 2A=01 101=01 FF=01 08=00 FF=01

Each word is a 16-bit address plus 8-bit data, MSB first, SPI mode 0 (AD9266 p.25). The values
are decoded against the datasheet in `dsp/CONVERTERS.md` 8.3. The one that matters for us is
0x14 = 0x81: two's complement, 1.8 V CMOS.

**The wiring is not known:**
- SM p.82: the RX ADC block is a blank box.
- SM p.83: J2, J1, N1, P2, P1 are unnamed stubs.
- SM p.61 (layout): these balls go through R521..R525, then leave the layer. R521 and R522 also
  meet C492 / C491.
- There is no routing analysis of ICOM's bitstream; the Cyclone 10 LP I/O configuration bits are
  undocumented.
- What the pulls say (DISC.BIN and word 42 on every run): J2, J1, P2 idle high, which fits CSB
  (30 k pull-up); N1, P1 idle low, which fits SCLK/DFS and SDIO/PDWN (30 k pull-downs).
- So the SPI master writes on a **candidate k** chosen at run time:

| k | CSB | SCLK | SDIO |
|---|---|---|---|
| 0 | J2 | N1 | P1 |
| 1 | J2 | P1 | N1 |
| 2 | J1 | N1 | P1 |
| 3 | J1 | P1 | N1 |
| 4 | P2 | N1 | P1 |
| 5 | P2 | P1 | N1 |

**Triggers:**
- The command word `AA 00 cc kk`, an own opcode with strict 32-bit framing like A7/A8:
  - cc bit 7 = go;
  - cc bit 0 = write only the format probe (0x14 = 0x80, then FF = 01);
  - cc bit 1 = probe value 0x81 instead of 0x80;
  - kk = candidate 0..5; 6/7 do nothing.
- At start-up, 10 ms after reset, if `P_ADC_SPI_BOOT_K` = 0..5. The OWN16 default is 7, i.e. never.

**Safety:**
- The balls are driven only during a sequence (14 words in about 0.4 ms) and released afterwards.
- Drive strength is 2 mA. P1 might be the ADC's OR output (it idles low), so a wrong candidate
  fights it at a few mA for less than 0.4 ms.
- The OR counter in word 21 reads back our own drive while P1 is driven (STATUS pass 11): ignore
  it during a write.

**Debug word 60:** [19] busy, [18:16] last k, [15:8] sequences sent.

**Sim:**
- `AA 00 80 04` and `AA 00 80 01` put exactly ICOM's 14 words on the candidate's balls, then
  release them.
- `AA 00 83 03` sends only 001481, 00FF01. `AA 00 80 06` drives nothing.
- No write at start-up by default. With BOOT_K = 4 the list appears once, done at 10.03 ms.

### Radio test plan: exact console script for diag 08K (c145dbe32015), owner present

OWN16 also accepts diag's existing `fpga adcreplay` words. `fpga adcreplay <k> icom CONFIRM` sends
`a88k0000`, which OWN16 turns into ICOM's 14 words on candidate k. `fpga adcreplay <k> test CONFIRM`
sends `a8ck0000`: only 0x14 = 0x80 (offset binary) and FF = 01. No diag change is needed.

**1. RADIO.CFG on the SD card** (keep the other lines as they are):

    fpga=OWN16.RBF
    fpgacrc=f6434f05
    adcprime=0

`dsp=` / `dspcrc=` stay at our IF-DSP program. Copy `out/fpga/ic705_fpga_f6434f05.rbf` to the card as
`\DIAG\OWN16.RBF`.

**2. Cold start:** switch the radio off at the power switch, wait 10 s, switch on. Autostart loads
OWN16 and our DSP and starts the receiver without priming. Generator: 7.0755 MHz, −50 dBm.

**3. Baseline:**

    fpga dbg

Note these lines:
- `ADC: ... max <a> min <b>` (word 20);
- `ADC format two's complement|offset binary (automatic) ...` (word 34);
- `balls J2 . J1 . N1 . P2 . P1 .` (word 42);
- the S-meter.

`fpga dbg` also records VERSION 46440f08, which `fpga adcreplay` checks.

**4. Probe, k in the order 4 5 0 1 2 3.**

If the baseline format is **two's complement** (the ADC is still warm), use the format probe:

    fpga adcreplay 4 test CONFIRM
    fpga dbg

- Success: word 34 now reads **offset binary**. Note k, then restore two's complement on the same
  k (`fpga adcreplay 4 icom CONFIRM`) and go to step 5.
- No change: try the next k (5, 0, 1, 2, 3).

If the baseline format is **offset binary** (cold ADC in pin mode), probe with the full list:

    fpga adcreplay 4 icom CONFIRM
    fpga dbg

- Success: word 34 reads **two's complement**, the ADC level rises to about max 175 / min 0
  (±110 LSB around +87), and the S-meter goes to about S9+23.
- No change: next k.

Each write takes under 0.5 ms; the receiver keeps running. While P1 is driven, an "OR" count in
word 21 is our own signal read back: ignore it. Word 60 counts the writes and shows the last k.

**5. Confirm:**
- `fpga adcreplay <k> icom CONFIRM` once more. Then `fpga dbg`: two's complement and the level
  stable. SINAD of the 1.5 kHz tone about 62 dB (sinad.py).
- Power-cycle (step 2) and repeat steps 3–5 for the same k once.

**Failure** (no k changes anything, or anything unexpected, e.g. the receiver stops or the S-meter
drops to S0 for good):
- no further k;
- **abort / restore:** RADIO.CFG back to `fpga=OWN15.RBF`, `fpgacrc=3a1d3870`, `adcprime=1`; power-cycle.
  That is the previous working state with priming.

**Afterwards:** report k. I then set `P_ADC_SPI_BOOT_K = k` and build. The list is then written
10 ms after every configuration, and `adcprime=0` becomes the normal setting.

## 2. Transmit path

### 2.1 What the FPGA can and cannot see (SM)

- **TXS / VTXS / UTXS** (sub-CPU gates) and **TXFS** (IF-DSP FLAG4) do **not** reach the FPGA.
  - p.83's net list has neither; TXS is drawn on p.82 (sheet 3/8), TXFS on p.81 towards 3/8.
  - The sub-CPU's TXS gate and the DSP's TXFS act on the RF chain directly. So "TX needs TXFS and
    the TXS gate" is enforced in hardware outside the FPGA, not by the FPGA.
- The FPGA sees:
  - the CPU's command words on DSPCS/DSPCK/DSPR (word 00 bit 23 = key);
  - the DSP's TX samples on DFX_TXIF (ball G1 to DAI_P03; SPEC 1);
  - its own route state (route 2 = DSP running).
- The FPGA drives:
  - DAC_D[11:0]: banks 4/5, IC401 (an AD9706 per the owner's board photo); 64.512 MS/s, offset
    binary, as ICOM writes the DAC register 0x02 = 00 (`dsp/CONVERTERS.md` 8.4);
  - AMS (AM transmit) and NASBS (always low).

### 2.2 Gate in OWN16 (`ic705_core.v`)

TX is on when all of these hold: `tx_on = TX_EN && word 00 bit 23 && route == 2 && !timer`.

- **Timer:** every word 00 with bit 23 re-arms it. After `P_TX_TMAX` = **1.0 s** without a new key
  word the gate closes; it reopens only with the next key word.
  - This matches the IF-DSP's own refresh rule: the key word is re-sent at least every 1.0 s,
    every 200 ms recommended.
- Route ≠ 2 (DSP reset or reboot) closes the gate at once. Un-key (word 00 bit 23 = 0) closes it.
- Closed means: DAC = 0x800 (mid-scale), AMS low, in the same clock.
- **Debug word 61:** [31] gate open, [30] key bit, [29] timed out, [23:16] number of timeouts.
- **Sim:** with TX_TMAX = 30,000 clocks the gate stays open for exactly 30,002 clocks after the key.
  With the default limit it stays open for the whole key-down. DUC tests in `test_top`: carrier at
  7.074 MHz + 6 kHz, level, and L = Q / R = I decoding.

### 2.3 TX sample format (settled with the IF-DSP agent, 2026-12-09)

- **Slot order:** DFX_TXIF L (first slot after FRM falls) = Q, R = I, z = R + jL. This is what ICOM's
  DSP sends (run evidence, SPEC 4.2) and what the DUC expects (`I cos − Q sin`, USB above the
  carrier).
- **Level:** carrier |z| = 0.2645 FS for CW / FM / RTTY. SSB PEP is limited to 0.2645 FS by the DSP;
  stock AM peaks reach 0.70 FS.
- **DUC scaling changed accordingly:** `P_TX_IN_SH` goes from 4 to 6, so link 1.0 FS = 18-bit full
  scale and nothing saturates below 1.0 FS.
  - The 0.2645 FS carrier now sits 11.6 dB below DAC full scale; a 0.75 FS peak is still unclipped
    (sim: +9.06 dB, linear).
  - Whether 0.2645 FS gives **stock** RF power at a given drive / APC setting is **not measured**:
    ICOM's DAC level was never captured. Calibrate it in the TX test: same power setting as ICOM's
    5 % run (0.57 W), compare the output. Change `P_TX_IN_SH` (one define) if the step is a whole
    6 dB multiple.
- TXFS, the zero words and the 48 frames after un-key are DSP / RF side.

### 2.4 Two images: OWN16 (TX_EN = 0) and OWN16T (TX_EN = 1)

- **OWN16** is the normal image: TX_EN = 0, the 12 DAC balls are plain inputs, nothing can
  transmit.
- **OWN16T** (Quartus macro `IC705_TX`): TX_EN = 1, and the DAC balls are outputs.
  - DAC_D[i] = the i-th ball along the resistor arrays R491..R493 (p.61): R11 T11 R12 T12 R13 T13
    T14 T15 R16 P16 N15 N16.
  - The AD9706's data pins run DB0..DB11 in order round the package (DATASHEET_CHECK 13), so DB(i)
    is either DAC_D[i] (**forward**, the reset default) or DAC_D[11 − i] (**reversed**).
  - Word **`AA 00 60 00`** selects reversed and **`AA 00 20 00`** forward (bit 13 = write, bit 14 =
    value). Word 61 bit 28 shows the order, bit 27 the TX image.
  - Gate, offset binary, mid-scale 0x800 whenever the gate is closed: as section 2.2.
  - Note: with the gate closed the DAC sees 0x800 in the forward order (0x001 reversed). In receive
    the TX chain is off (TXS low), so this does not matter.
  - Caveat from M3: all 12 DAC balls read high with nothing driving them (DISC.BIN). No pull is
    known; OWN16T drives them, as ICOM's FPGA must.

### 2.5 First TX test with OWN16T: prove the DAC ball order

Setup: 30 dB / 50 W pad into the Siglent; 14.100 MHz CW; lowest power setting; key for at most 1 s
each time. The DSP sends a steady carrier, I only, at **|z| = 0.01 FS**: 31.6 dB below the 0.2645 FS
carrier.

Why a small carrier decides it: in offset binary the code steps across mid-scale 0x7FF ↔ 0x800 at
every zero crossing, and all 12 bits flip there.
- **Right order:** the DAC follows the sine.
- **Wrong order** (forward vs reversed): each crossing becomes a full-scale code jump, i.e. a
  large glitch at 2 × f per cycle.

| Order | What the Siglent shows (span 0..100 MHz, then ±50 kHz around 14.1 MHz) |
|---|---|
| right | one clean line at 14.100 MHz, about 32 dB below the full-drive carrier of the same power setting; harmonics only from the PA, well down (LPF L4); DAC images at 64.512 ± 14.1 MHz suppressed by the LPF |
| wrong | the line at 14.1 MHz is not the strongest thing on screen: a comb of strong lines at multiples of 14.1 MHz, a broadband pedestal, and total power far above what 0.01 FS should give. The ALC / PA protection may react. **Un-key at once.** |

Steps:
1. Load OWN16T. Read `fpga dbg`: word 61 shows TX image 1, order forward (bit 28 = 0).
2. Key for 1 s at 0.01 FS (forward). Capture the screen.
3. Send `AA 00 60 00` (reversed), key for 1 s. Capture the screen.
4. Keep the order that gives the clean line. If neither is clean: stop. The DAC wiring is then not
   one of the two array orders.
5. Then raise the level in steps (0.03, 0.1, 0.2645 FS) at 5 % power, and compare with ICOM's 0.57 W
   run (level calibration, section 2.3).
6. I make the right order the reset default (`P_DAC_REV_DEFAULT`).

The console command that sends `AA` words is the diag's job: today only `dsp word` (kept-program
mode) can send arbitrary words. A small `fpga aa <hex>` like `fpga opt` would do it.

## 3. TX test OWN18T + IF-DSP 23H: the DSP stops at the key (2026-12-10, desk / sim)

Radio: the DSP answers before the key; as soon as the key word acts, it stops servicing the link (no
HSK0, no replies), and there is no RF.

**(1) Who clocks SPORT2 A (DFX_TXIF).** The FPGA, always, in RX and TX alike.
- Stock DSP 3.06 routes every SPORT's CLK to DAI_P04 (BCLK) and FS to DAI_P14 (FRM). All SPORTs
  are clock / frame slaves; SPCTL 0x24189F0 for the transmitters, i.e. MSTR = 0
  (`dsp/docs/ref/sharc.md` "DAI", FUN_sw_0012d949). SPORT2 A transmits on DAI_P03 = DFX_TXIF.
- Schematic: BCLK B3 → R544 → IC202 L14 DAI_P04 via R246; FRM A3 → R536 → N14 DAI_P14 via R244
  (p.83, p.81). DFX_TXIF G1 ← DAI_P03 (SPEC 1).
- OWN18T: BCLK and FRM come from `timing.v`, free-running from clk_sys. DFX_TXIF is a pure FPGA
  **input** in both images (`ic705_fpga_top.v`); the FPGA never drives it. The only FPGA outputs
  that change with the key are DAC_D[11:0] (from 0x800 to the DUC word) and AMS (AM only).
- The stock bitstream's I/O was never captured, but it must clock BCLK / FRM the same way: the
  stock DSP is a slave on them, and the FPGA is their only driver (SCHEMATIC_AUDIT 3.1).

**(2) Can the TX gate stop clocks or frames?** No. The gate (word 00 bit 23, route 2, 1 s refresh,
TX_EN) only selects DAC_D and AMS. `timing.v` is held **only** during an A9 debug read: frz from the
8th DSPCK bit of an A9 frame until DSPCS rises.
- New check in `sim/test_own16.py` ("keyed"): while keyed, FRM and BCLK run at 64 BCLK per FRM, and
  DFX_TXIF is read once per frame (74 frames, 4773 BCLK, 75 words). Pass.
- Caveat: an `fpga dbg` during the key stops BCLK for the read (a few ms). A DSP whose core writes
  to SPORT2 without checking the buffer stalls for that time, then resumes. That is not permanent,
  and the test had no dbg at the key.

**(3) DAC path timing.**
- Key word committed at its 32nd DSPCK bit → the gate opens on the next clk_sys edge (route 2,
  TX_EN).
- The DUC runs continuously from DFX_TXIF, so the first samples are whatever the DSP sends (its zero
  words). Latency DFX_TXIF → DAC is the 256-tap interpolator plus the CIC: about 0.35 ms.
- Un-key closes the gate in the same clock: DAC 0x800, AMS low.

**Conclusion.** Nothing in OWN18T stops the DSP's clocks at the key. A SHARC stall on its first
SPORT2 writes means **SPORT2 A is not shifting**, i.e. a DSP-side set-up in 23H. For the IF-DSP
agent to check:
- SRU: SPORT2 A CLK ← DAI_P04, FS ← DAI_P14, data → DAI_P03, with the pin buffer enabled (PBEN) for
  P03;
- SPCTL2 slave (MSTR = 0), I2S (OPMODE), as stock: 0x24189F0;
- the enable order (SPEN after the SRU routing; the transmit buffer pre-filled with at most 2 words
  before SPEN);
- writes only when TXS shows room, or by DMA as stock (chained, CSPxy = 8);
- a stock-like build: keep SPORT2 A enabled all the time, sending zeros in RX, instead of enabling it
  only while keyed.

**OWN19T: not needed for this fault.** One improvement for clean keying: hold the DAC gate open for
48 frames (1 ms) after un-key, so the DSP's ramp-down passes. Un-key today cuts the DUC output
mid-ramp, which can click. That is a few lines in `ic705_core.v` and is still fail-safe: a lost link
or the 1 s timer closes it at once.

## 4. TX test OWN18T + IF-DSP 23J: "TX SPORT stalled" (2026-12-13, desk check of the pins)

**BCLK / FRM in OWN18T vs OWN18.** Same `.qsf` lines in both images; the TX image differs only by
the `IC705_TX` macro (DAC_D outputs, TX_EN = 1).
- Fit report: BCLK B3, FRM A3, MCLK A2, DFR_RXIF D1 are 3.3-V LVCMOS outputs at **2 mA** (the only
  strength Cyclone 10 LP offers for 3.3-V LVCMOS; Quartus warns "Missing drive strength"), no pull,
  bank 8 / 1.
- These are the same buffers that clock SPORT4 A (DFR_RXIF), SPORT3 A (scope) and the codecs, all
  working on the radio. The SHARC's SPORT2 A takes its CLK / FS through the SRU from the **same
  pins** DAI_P04 / DAI_P14. If SPORT4 shifts, the pin-level clocks are there for SPORT2 too.

**DFX_TXIF (FPGA G1 ← IC202 L1 DAI_P03, SM p.81 / p.83).**
- In the FPGA it is a plain 3.3-V LVCMOS input, weak pull-up off, no output buffer in either image
  (fit: "Input"). Nothing on the FPGA side can load or fight it.
- An undriven DAI_P03 (pin buffer not enabled in the SRU) only gives the FPGA a floating input. It
  cannot stop the SHARC's SPORT from shifting: the shift clock is internal to the SHARC, from
  DAI_P04 via the SRU.

**A second clock / frame pair for TX in stock?** None on the schematic. The FPGA–IF-DSP DAI nets on
p.81 / p.83 are:

| Net | DAI pin |
|---|---|
| BCLK | P04 |
| FRM | P14 |
| DFR_RXIF | P01 |
| DFR_SCIF | P07 |
| DFR_WFM | P06 |
| DFX_TXIF | P03 |

MCLK goes to CLKIN, not to a DAI pin. There is no other FPGA-to-DAI clock net. Stock 3.06 routes
every SPORT, including 2A, to P04 / P14 (sharc.md "DAI"). The stock bitstream's pin configuration
cannot be read from the .rbf (no I/O bit database); the schematic leaves no alternative.

**Conclusion.** The stall is inside the SHARC set-up of SPORT2 A in 23J. The checklist of §3
applies: SRU CLK / FS sources of SPORT2 A = DAI_P04 / DAI_P14 (compare the SRU_CLKx / SRU_FSx
fields with the SPORT4 A ones, which work), SPEN / MSTR / OPMODE as stock 0x24189F0, and the P03
pin-buffer enable for the data. A quick DSP-side proof: route SPORT2 A's clock exactly like SPORT4
A's (the same SRU field values) and read SPORT2's status bits with the key up.

**Robustness note (not the cause):**
- BCLK, FRM and MCLK each drive five or six loads through 22 Ω at 2 mA buffers.
- If edge quality ever matters, a later build could switch them to "3.3-V LVTTL" at 8 mA. The DSP
  thresholds are the same, and the high level stays ≥ 2.4 V.
- That would change the outputs' edge rate and EMI. Measure first with a scope probe on BCLK at the
  SHARC end.

## 5. TX power per band: 630 m and 4 m (2026-12-13, product v17)

Radio, DIAG08U + OWN18T + 23M, carrier, power 25 %, Siglent via 50 dB pad (`out/radio2/tx_bands_08u.txt`): 160 m .. 70 cm
about 2 W everywhere, but **630 m (475 kHz) about 40 mW with the 2nd harmonic (949 kHz) only 12 dB down**, and **4 m (70.2 MHz)
about 0.13 W**. Marks: [SM p.N] = PDF page of the service manual (extracts in `out/sm/v17/`), [RE] = stock data / our tables,
[inf] = inference.

### 5.1 What the stock firmware selects

| | band-table row | LPF (PA unit, latching) | TX drive path | cal group | sub-CPU gates |
|---|---|---|---|---|---|
| 630 m (475 kHz) | 0 (30 kHz..1.6 MHz) | L1 (offset 8 = 0x01) | TXF3S "0.03~25 MHz TX", no filter, IC432 amp | g0, HF sub-band 0 (same POCV / DRIV bytes as 1.84 MHz) | TXS |
| 160 m | 1 (1.6..2 MHz) | L1 | TXF3S | g0, sub-band 0 | TXS |
| 4 m (70.2 MHz) | 24 (60..74.8 MHz) | L7 "50M/70M" | TXF2S (HPF fc 50 MHz), "LPF fc=75MHz (25~75MHz TX)" | g2 (70 MHz: corr = d[6], DRIV from cal 0xF4..0xF6, no frequency interpolation) | TXS |

[RE main/firmware/rtcore/tx_tab.c rows 0, 1, 24; main/diag/M_TX.md 3-4; SM p.76, p.95]. Rows 0 and 1 differ only in the receive band-pass
select. Row 24 equals the stock trace at 70.2 MHz (all frames and D/A words, main/diag/M_TX.md 3) and its labels agree with the
SM: **the 4 m band-table row is correct; nothing changed.** The sub-CPU selects nothing band-specific below 1.6 MHz or at
70 MHz (TXS only below 74.8 MHz; `FC 0D 07` below 25 MHz, `03` above).

### 5.2 630 m: there is no low-pass filter for it

- The lowest TX low-pass, L1, is labelled **"1.9M (0.03~2 MHz)"** [SM p.95] / "LPF 0.03~2.0MHz" [SM p.76]: a 5th-order elliptic
  low-pass for 160 m (cut-off about 2.2-2.5 MHz [inf]). It passes 475 kHz **and its 2nd / 3rd harmonics (950 kHz, 1.43 MHz)
  unattenuated** - exactly the measured 2f at -12 dBc.
- The PA drain chokes / coupling (L932 10 uH, L1157 6.8 uH, 0.01 uF couplers [SM p.93]) are sized for 1.8 MHz and up: low
  reactance at 475 kHz = lost gain and a reactive load [inf].
- 630 m is not a TX band of any IC-705 version: USA TX from 1.8 MHz, EUR from 1.81 MHz [SM p.4].
- Open point: on 2026-12-07 (ICOM chain) 472-479 kHz was only ~4.6 dB below 1.8 MHz (`out/radio1/txsweep_lf_10pct.csv`); on
  our chain it is ~17 dB below. The extra ~12 dB is not explained by hardware, table or calibration (possibly ICOM's ALC raising
  the drive) [inf]. Irrelevant for safety: even at full level the harmonics are not filtered.

### 5.3 4 m: hardware roll-off + (very likely) uncalibrated 70 MHz group

- 2026-12-07: 0.51 W at 60 MHz, 0.26 W at 65 MHz, 0.04 W at 70.2 MHz with constant calibration over the row -> a roll-off at
  the edge of "LPF fc=75MHz" / L7 (33-75 MHz) [SM p.76, p.95] [inf].
- The factory alignment skips every 70M item on versions without 4 m ("Touch [v] to skip": IDV, TX POWER SET, power points,
  gain, ALC, drive, SWR) [SM p.23, p.27]; this radio is the EUR plan with 4 m TX off by diode (705-qemu research
  region_diodes.md). So cal group 2 (+0x36..0x41, +0x6E..0x75, +0xF4..0xF6) is probably still the ROM default.
- To settle it: a read-only EEPROM dump of cal 0x34-0x41, 0x6E-0x75, 0xF4-0xF6 (reads are allowed).

### 5.4 Recommendation for the owner, and what v17 does

1. **630 m: never into an antenna without an external 630 m low-pass filter** (2f only 12 dB down; IARU / legal limits
   need ~-43 dBc or better). v17 default: below 1 MHz the power is **capped at 25 %** (= the measured ~40 mW, whatever the
   RF power setting says; `main/firmware/rtcore/tx.c` TX630_PCT), MENU > Receiver > "630 m TX" reads "max 25 % ~40 mW: no LPF, dummy load
   only", the application says so at every 630 m key-up, the console `tx tune|key` answer and the log say "630 m: capped to 25 %".
   Options for the owner: (a) keep this (dummy load / external LPF only), (b) disable 630 m TX entirely until an external LPF
   is declared (one line: remove 472-479 kHz from `hamb[]`), (c) with an external LPF, a later build could raise the cap after a
   measurement. My recommendation: (a) now, (b) if the radio is ever used without a dummy load on 630 m.
2. **4 m: no table change.** Expect ~0.1-0.5 W; before treating 4 m as a usable band, dump the group-2 calibration bytes
   (5.3) and, if they are defaults, align group 2 (drive / power points) on the Siglent - a separate, owner-approved task.

### 5.5 4 m: the cause - group 2's PA bias was never aligned (20261220v68)

Radio 2026-12-20, fw v66, TUNE `tx power 10`, Siglent via 50 dB: 0.475 MHz 0.93 W, 7.074 0.77, 50.1 0.73, **70.2 0.02 W (-16 dB)**,
144.0 0.56, 432 0.65 W.

Ruled out (fw-tx/4m_drive prints the words of 50.1 and 70.2 MHz side by side):
- Band table / filters: row 24 equals ICOM's trace at 70.2 MHz (test_m_tx STOCK_TRACE). PA low pass L7 "50M/70M(33~75MHz)" [SM p.92];
  receive / transmit band pass B8 "60.00~74.79M" (a high pass with IF traps) [SM p.91]; exciter "LPF fc=75MHz (25~75MHz TX)" [SM p.76].
- LO filter: rows 21..24 leave LOF1S..3S low. IC221 (CTL3 = LOF3S, CTL2 = LOF2S, CTL1 grounded) and IC271 (CTL1 = LOF1S, CTL2 = LOF3S,
  CTL3 = LOF2S), both NJG1667, mirror each other's ports [SM p.90]: with one truth table (CTL1,2,3) 010 -> P4, 001 -> P2 the 25..40 MHz
  state (LOF2S) reaches L261 82 nH / L262 100 nH at both switches and the 75..225 MHz state (LOF3S) L241 18 nH / L242 27 nH at both;
  000 -> P3 is L251 56 nH / L252 68 nH at both, the "fc=113.85MHz" low pass [SM p.76]. A ladder model of the
  L251 filter passes 0.0..-0.3 dB from 60 to 125 MHz: the 109.05 MHz LO of 70.2 MHz (centred plan; ICOM's 109.35) is well inside.
  IC221 CTL1 is grounded; UNLK goes to the LO amplifier IC211 ON/OFF, not to the switch.
- IF plan: the 2026-12-07 run (ICOM's sub-CPU, ICOM's LO plan) had the same roll-off (60 / 65 / 70.2 MHz -3.7 / -5.4 / -10.3 dB on
  the analyzer against 50..54 MHz, same words over the row).
- POCV, TRAPV, the IF-DSP words: equal on both frequencies.

The cause: ICOM's factory alignment offers "Touch [v] to skip the adjustment" for every 70M item and only for those - 70M FINAL ID SET,
FINAL IDV, DRIVER IDV [SM p.23]; 70M TX POWER SET, TX Total Gain, Power MIN..TUNE, AM Ratio, ALC, Drive [SM p.27]. On a version without
4 m (this radio: EUR plan, 4 m TX opened by txcode 1, 705-qemu region_diodes.md) they are skipped, so cal group 2 keeps ICOM's ROM
default. For the bias that is **FIDV = DIDV = 0** (cal +0x126 / +0x12B; ROM block `cal_default` +0x124..0x12D all 0): the PA final Q945
and the driver Q931 (bias IC916, FIDV / DIDV from IC131 [SM p.76]) get no gate bias at 60..74.8 MHz, where every aligned group has its
idling current (50M DRIVER IDV "EA"; FINAL IDV set automatically by the radio - the "reference + 60 mA" of SM p.23 is the HF DRIVER ID item; see section 11). Two class-C stages give little gain at a low drive, so the APC
(POCV vs the forward coupler L781 after the low pass [SM p.77 IC1051, p.92]) never reaches its target: DRIV-limited. That fits the
measurements: the deficit is largest at the lowest power (70.2 MHz: -12 dB at 25 % on 2026-12-13, -16 dB at 10 % now). The emulator
shows the words: with a EUR-like block (groups 0/1/3/4 biased, group 2 ROM default) v66 sends FIDV / DIDV 90 / 232 at 50.1 MHz and
**0 / 0 at 70.2 MHz**. Group 2's drive bytes (37 61 99), Po points and power curve are also the ROM default.

v68: with group 2's FIDV / DIDV at the ROM default and group 1's aligned, band row 24 uses group 1's bias (`bias4m`, default on; the
same two transistors, the idling current this radio was aligned for at 50 MHz). Nothing else changes, no other band changes. Console
(RAM only): `tx cal` (the block's transmit bytes per group, read only, each marked ROM default / aligned), `tx bias4m on|off` (A / B),
`tx drv4m <0..100>` (DRIV counts added in row 24 if the drive is still short; default 0). Not done: a frequency-dependent drive table
- the 2026-12-07 roll-off over 60..70 MHz was measured with no bias and says nothing about the biased PA.

To measure: `tx cal` first (expect g2 FIDV / DIDV 0 / 0 "ROM default: never aligned"; if group 2 is aligned, v68 changes nothing and
the cause is elsewhere). Then 70.2 MHz TUNE `tx power 10`: `tx bias4m off` (= v66, ~0.02 W) against `tx bias4m on`; Id idle in TX
(the log's `tx status`) should rise to about the 50 MHz value. Then 25 / 50 / 100 % and 60.0 / 65.0 / 70.2 / 74.0 MHz; if the power is
still short, `tx drv4m 10 / 20 / 30` and report the numbers for a fixed table.

## 6. v17: tone key and mic monitor split (2026-12-13)

- `tx key <s> tone`: 7E 02 03 00 (23O's internal 1 kHz test tone) is sent in place of 7E 02 00 00 before the mode words, so
  the tone is the source from the first sample; 7E 02 00 00 at the un-key (also after a failed key-up). The firmware console
  itself never blocked during `tx key` (fw-tx/tone sends `tx tone on` during `tx key 5`); the radio test's block was in the
  host-side console client waiting for the key to end. Test fw-tx/tone_key.
- Microphone monitor: 23O offers only E000001C (|IN_MIC| peak since the key, raw codec input, reset only at the key) and
  E000001D (since power-up) - **no mean / RMS word** (dsp/src/board.inc p18_dbg 1C..4D). v17 reads E000001C at key + 300 ms
  (= peak of the first 300 ms) and at every 200 ms refresh after it; a higher value later = a new maximum after 300 ms (value,
  time, count). If the first 300 ms already read 0.999 the later window cannot be separated by the peak alone; then the
  voice-detector flag (class-0 bit 5) count after 300 ms tells continuous level (hum / clipping: ON in most polls) from a
  transient (off). Wanted from the IF-DSP agent (23P): a read-and-clear peak word and a mean-square word of IN_MIC. Test
  fw-tx/mic_split.
- Stock order checked: MICBS (IC111 DA4 = 0xFF iff st+0x360 == 1, FUN_2011b538 / 2011b488) is written in the refresh pass
  of a TX change, i.e. together with the key-up, not before it (705-qemu research tx_jacks.md: SEND -> TX, RXS low, MICBS on)
  - the product does the same (MICBS 255 just before SCTXS). The stock CPU neither ramps the mic gain nor mutes the mic after
  the key: the state-2 word is 00800102 (bit 2 clear from the start, main/diag/M_TXMOD.md 2). The only ramps are inside the DSP:
  the audio soft start 1/240 per sample (5 ms, ICOM 12e5cf, also in 23O tx.inc) and the RF ramp of word 00 bit 4. ICOM's DSP
  also has a MIC1 soft mute on word 02 bit 12 (dsp/ICOM_FINDINGS.md 12), not used by the stock key sequence and not in 23O.
  So nothing to copy; no mute / ramp added.

v18 (2026-12-13): IF-DSP 23Q (codec IC251 mono, robust R-slot reader) replaces 23O; the radio showed v17's constant 0.999 peak was 23O reading the open LIN1 (L) slot after a slipped word, not a MICBS transient or hum. The monitor adds 23Q's E0000056 (mean) / E0000057 (mean square) as RMS and dBFS (`tx status`, un-key log).

## 7. v19 (2026-12-14): IF-DSP 23S mic conditioning, mic gain 25 %, TX unlocked at every frequency

### 7.1 Why (owner whistle test, v18, USB 7.074 MHz, 10 %)

Tone 1460 Hz at full PEP, carrier -40 dBc, opposite side band -55 dBc, 2nd audio harmonic -34 dBc, 3rd -47 dBc; mic monitor RMS
-7.5 dBFS (raw codec, E57), peak 1.000, mic gain 50 % (word 58 byte 0 = 0x80 = x 4). Silence: DC 0.0172 FS (E56), RMS -35 dBFS.

What the model says about the causes (dsp/tools/txcheck.py, 23Q and 23S):
- The DC alone does **not** make a carrier in our DSP: every voice mode already has a high pass in front of the modulator (SSB:
  4th-order Butterworth >= 100 Hz, AM 200 Hz, FM ICOM's 80 Hz set); 23Q with a full-scale DC on the microphone gave the carrier
  126 dB below a tone (group mic). The DC did, however, sit in front of the speech compressor and the soft start.
- Gain staging: mic gain 0x80 multiplies the codec sample by 4 (+12 dB) [I 128ecb]; the whistle (-7.5 dBFS RMS = peak ~0.6)
  came into the modulator at ~2.4, i.e. ~16 dB over the SSB PEP point (0.37733). All that over-drive was taken by the
  complex-envelope limiter after the modulator (tx_alc, |z| <= 0.37733 x 0.70087). Limiting the envelope of a tone plus its
  2nd harmonic (the codec / mic chain clipped: peak 1.000) makes 3rd-order products exactly at 2 x 1460 - 2920 = 0 Hz
  (the "carrier") and 2 x 2920 - 1460 = 4380 Hz (the "3rd harmonic"). So the -40 dBc "carrier" is most likely an
  intermodulation product of over-drive, not the DC [inf - to be confirmed on the radio with 23S, 7.4].
- The microphone level (E56 / E57) is measured on the RAW codec sample, before word 58: the mic gain does NOT change it. The level
  that the gain changes is the modulator input: new word E5A (7.2).

### 7.2 IF-DSP 23S (dsp/src/tx.inc, board.inc; radio file O705RX23S, crc32 7fe538cb, 107136 B)

- **DC block** on IN_MIC: one pole, -3 dB at 100 Hz, unity at Nyquist (y = a y' + (1 + a)/2 (x - x'), a = exp(-2 pi 100 / 48000));
  runs every frame (also in receive), so it is settled at the key. The filtered sample IN_MICH replaces IN_MIC in ICOM's mix;
  VOX, E1C / E1D peaks and E56 / E57 stay on the RAW sample (E56 keeps showing the codec's DC).
- **Peak limiter / AGC into the modulator** (only for the mic mix, 7E 02 00 xx): after the band pass / FM filters, before CTCSS /
  DTCS and the modulator. Envelope = max(|x|, env) with a 10 ms hold, then a 300 ms release (x 0.99993056 per frame); gain =
  min(1, T / env): |audio| <= T always (instant attack; a steady tone has zero gain ripple: THD -74..-96 dB in the model).
  T = -3 dB of the mode's full scale: SSB 0.70795 x 0.37733 = 0.26713 (PEP - 3 dB: the after-modulator limiter no longer acts on a
  tone), AM 0.70795 (m = 0.71), FM / FM-N 0.70795 x the rated deviation (3.54 / 1.77 kHz). Below T nothing changes.
- 7E 02 01 / 02 (CPU audio / IQ) and 7E 02 03 (the internal 1 kHz test tone) do not pass the limiter; the test tone's
  DFX_TXIF stream is bit for bit that of 23Q (txcheck group limiter, sha256 of 26000 words, USB / LSB / AM / FM).
- Debug words (E00000kk via the identity query): **59** IN_MICH mean (~0.5 s; ~0 = the DC block works), **5A** modulator input mean
  square re the mode's full scale (~0.5 s; RMS dBFS = 10 log10), **5B** limiter gain now, **5C** lowest limiter gain since the key
  (= the largest gain reduction), all float bits. E56 / E57 unchanged (raw).
- Laws that changed (txcheck updated): a strong mic tone now ends at T (SSB |z| = 0.1872 instead of 0.2645), AM over-modulation
  is capped at m = 0.71, FM -10 dBFS gives 3.54 kHz (was 5 kHz); the 100 Hz pole is included in the expected pass band / FM
  pre-emphasis curves; SSB multi-tone level test at -40 dBFS per tone (was -36, its peaks reached the limiter).

### 7.3 Product v19

- **Mic gain default 25 %** (word 58 byte 0 = 0x40 = x 2; was 50 % = 0x80 = x 4), RT-core MICGAIN_DEF and the application's
  rad_mic_gain; settings stay in EEPROM only (stored values win; the radio image has EEP_WRITE_ENABLE=0, so it uses the default).
  Choice from the data: at 50 % the whistle (-7.5 dBFS raw) put ~+4.5 dBFS (re 1.0) into the modulator; -6 dB puts a
  whistle-level voice at about -1.5 dBFS re 1.0 and normal speech (assumed ~10 dB below a whistle, -17.5 dBFS raw) at about
  -11.5 dBFS re 1.0 = -3 dB re the SSB PEP: inside the asked -15..-10 dBFS window, the peaks taken by the 23S limiter (a mild
  compression). Check on the radio with E5A / E5C (7.4) and adjust with `tx micgain`.
- `tx status` (mic monitor, also one log line at every voice un-key):
  `limiter: gain x dB (E5B), max reduction y dB (E5C); mod. input RMS z dBFS (E5A); mean after DC block m (E59)` (every 200 ms
  refresh reads E5C and E5A, every second one E5B and E59).

### 7.4 TX at every frequency (owner decision 2026-12-14)

- The RT-core refuses nothing by frequency any more: no "armed band" check (TX_ARM's band edges are informational), no drop when
  the frequency leaves the band while ARMED, no 25 % cap below 1 MHz (v17), no MENU "630 m TX" item.
- ONE table of standard bands in `main/firmware/rtcore/tx.c` hamb[] (IARU Region 1 + Poland): 472-479 kHz, 1810-2000, 3500-3800,
  5351.5-5366.5, 7000-7200, 10100-10150, 14000-14350, 18068-18168, 21000-21450, 24890-24990, 28000-29700 kHz, 50-52 MHz,
  70.0-70.3 MHz (was 70.5), 144-146 MHz, 430-440 MHz.
- 20261222v93: the table is chosen by the stored key `region` (MENU > Receiver > Band plan): 1 = this table (IARU R1 + Poland, default),
  2 = IARU R2, 3 = IARU R3, 4 = Japan (2026-12-22; the default when the starting bootloader is J-keyed) - every edge and source in
  `docs/BANDPLANS.md`. Everything below follows the chosen region, "R1" = the default.
- Outside it (any key: PTT, mic PTT, CW break-in, TUNE, console): log `tx: WARNING <Hz>: outside the IARU R1 amateur bands
  - transmitting (no block)`, EV_TX_STATE.flags bit 0 (O705_TXF_OUTBAND, the former rsv byte), `tx status` "band outside
  the IARU R1 amateur bands", "band warning: ...", "keyed outside the amateur bands N times (last <Hz>)", the console `tx tune|key`
  answer ", WARNING: ...". The application: message "TX outside the IARU R1 amateur bands" at the key, the info line shows it all the time
  while ON, the TX label reads "TX!" / "TUNE!", MENU > Transmit "ON (...) - TX outside the IARU R1 amateur bands". (v19 .. v92 said
  "OUTSIDE the standard bands" plus a Polish suffix; English only since 2026-12-22.)
- Below 1.8 MHz additionally flags bit 1 (O705_TXF_NOLPF) and "no LPF" (5.2: the radio has no transmit
  low-pass there; 630 m inside the table gets the note too, the application says "TX <1.8 MHz: no LPF, 2nd harm. about -9 dBc").
- Every frequency still gets a stock band-table row (rows from 30 kHz, `band_of`), i.e. the relays / LPF / D/A group of the
  nearest lower row; outside the bands that is untested territory (harmonics, PA match): Siglent + dummy load first.
- 5.4 item 1 (the 630 m cap) is superseded by this decision.

## 8. v20 (2026-12-14): IF-DSP 23U - SSB TX 2.1 / 2.4 kHz after the limiter, start-of-key mic blank, codec mic amp -3 dB

### 8.1 Why (radio v19, USB 7.074 MHz, 10 %, Siglent RBW 30 Hz)

- Owner decision 2026-12-14: the SSB transmit audio must be 2.1 - 2.4 kHz wide, not 2.9 kHz. v19's speech envelope was -18 dB at
  2.9 kHz, -26 dB at 3.5 kHz, -29 dB at 4 kHz re the 190 Hz peak: the only upper edge was ICOM's word-22 band pass (4th-order
  Butterworth, 2900 Hz with the product's word 22 = xx xx 13) IN FRONT of the 23S limiter, so the limiter's own products were not band
  limited at all (txcheck txbw, 23S behaviour: white-noise bursts at gain 255 put -9 dB (3.0-3.5 kHz) / -12 dB (3.5-12 kHz) re the
  in-band peak on the air; a whistle + its 2nd harmonic -41 dB above 3.5 kHz).
- The codec peak (E1C) was 1.000 in the first 300 ms after EVERY key, whistle and speech, and the limiter's max reduction was 12.5 -
  17.6 dB. Cause, from the code and the model (not measured on the radio): the RT-core switches the microphone supply on 0.6 ms before
  the key word (`dac_set(DM, CH_MICBS, 255)`, the stock order); IC261's step (plus the PTT click) goes through C252 1 uF into IC251 RIN1
  at +21 dB and clips the ADC; the 23S DC block passes the step's edge (a spike ~0.98 FS x the mic gain into the limiter, 23 dB over
  its target); the limiter's envelope then holds 10 ms and releases over 300 ms, so the first ~0.6 s of every over was compressed by up
  to ~17 dB. txcheck blank reproduces it: a 0.99 FS DC until key + 25 ms gives E1C 1.0, E5C -23 dB and the following speech tone
  held 19.9 dB down by the release; with the 23U blank E5C stays 1.0 and the tone is at its full level 50 ms after the key.

### 8.2 IF-DSP 23U (dsp/src/tx.inc, board.inc, gen_tx_tables.py; radio file O705RX23U, crc32 12936d7e, 107944 B)

- **SSB low pass after the limiter** (tr_cta -> `lm_nlp`): USB / LSB, the mic mix (7E 02 00 xx) only, a 7th-order elliptic low pass
  (0.2 dB ripple, 60 dB stop band; closed-form design in gen_tx_tables.py, the generator refuses tables that miss the mask), 4 bq4
  sections (35 instructions). Edge 2400 Hz (stop band from 3029 Hz; -54 dB at 3.0 kHz, <= -60 dB from 3.5 kHz) or 2100 Hz (stop band
  from 2654 Hz; -66 dB at 3.0 kHz, <= -60 dB beyond). The low cut stays ICOM's word-22 high pass (100 Hz, 4th order). The pass band
  peaks at exactly 0 dB (odd order, unity at DC), so it never raises a level the limiter set; the ringing and the SSB analytic envelope
  are covered by the SSB limiter target, now **-4 dB of the PEP ceiling** (0.23808, was -3 dB = 0.26713): in every over-drive case of
  txcheck txbw the after-modulator ceiling limiter tx_alc never acts (E5F = 1.0; at -3 dB it acted by up to 0.2 dB with odd harmonics
  at gain 255). That is the "limit, filter, final clip-free check": E5F reports the check on the radio too.
- **7E 06 mm bb** (our extension word, CONTRACT.md 7): bb 0x15 -> 2100 Hz, 0 -> no low pass (23S), else 2400 Hz (default before any 7E 06);
  mm = start-of-key blank in 10 ms steps (0..20, default 5).
- **Start-of-key blank**: the DC-blocked mic term of ICOM's mix is 0 for mm x 10 ms after tx_begin, then rises linearly over 10 ms
  (BLKE; mm = 0: neither blank nor rise = 23S exactly). VOX, E1C / E1D, E56 / E57 stay on the raw sample. Applies to every voice mode
  (AM / FM get the same blank; their filters are unchanged).
- **Codec mic amp -3 dB**: IC251 02 = 06 (MGAIN +18 dB, AK4951 p.15 note 14) instead of ICOM's 07 (+21 dB), also 86 instead of 87 in
  the speaker-on list: 3 dB more ADC headroom. Not compensated: the drive into the modulator and E1C / E56 / E57 are 3 dB lower for the
  same voice; MENU > Mic gain stays 25 % (raise to ~35 % on the radio if the speech drive is too low: E5A / E5C).
- Debug words: **5D** largest raw |IN_MIC| after the blank (float), **5E** BLKZ (frames) << 16 | edge Hz, **5F** lowest tx_alc bound
  ceiling / |z| since the key (float, 1.0 = never acted).
- The 7E 02 03 test tone: DFX_TXIF bit for bit as 23Q / 23S (txcheck limiter: sha256 of 26000 words, USB / LSB / AM / FM, with and without
  a -0.5 dBFS mic tone): the low pass is in the TXMM = 0 branch only, the tone replaces the mix after the blank.
- The USB-codec input (IC301, word 58 byte 2) and DCR_PLAY R in the mm = 0 mix are band-limited too (same branch); the WSJT path
  7E 02 01 and the IQ path 7E 02 02 are not.
- Cost: USB from the microphone 1462 instructions per transmit frame, worst transmit case 1499 (v19: 1360; limit 2500 of 5120 cycles).

### 8.3 Product v20

- Every voice key-up sends `7E 06 mm bb` after 7E 02 00 00 (or 7E 02 03 00) and before the mode / key words; default 7E 06 05 18.
- Setting **txbw** (RT-core, RAM; 2100 | 2400, default 2400), console `tx bw [2100|2400]`, MENU > Receiver > **TX bandwidth**
  (2.1 / 2.4 kHz; stored by the application as `ssbbw` in the settings store - EEPROM only, RAM in the EEP_WRITE_ENABLE=0 image).
  Setting **txblank** (0..200 ms, 10 ms steps, default 50), console `tx blank [ms]` (RAM only). A change while keyed in a voice mode is
  sent at once.
- `tx status` / the un-key log: `codec peak after the blank x (E5D); SSB TX filter 100-2400 Hz, blank 50 ms (E5E); ALC ceiling min
  y dB (E5F, 0 = never acted)` beside the v19 lines ("mic peak since the key" E1C still includes the key-up).

## 9. v21 (2026-12-14): IF-DSP 23W - codec headroom + make-up, noise gate, mic-release mute, TX / RX equalizer; CW element timing

### 9.1 Why (radio v20, USB 7.074 MHz, 10 %, Siglent RBW 30 Hz)

- The 2.4 kHz SSB filter is verified (speech -60 dB at 3 kHz); silent-mic carrier -74 dBc.
- E5D (raw codec peak after the 23U blank) was 1.000 in whistle AND speech, E57 (raw RMS) -19..-21 dBFS, limiter max reduction
  17.7..19.7 dB. A whistle at -19 dBFS RMS peaks at -16 dBFS: the voice did not clip. **Root cause (code + schematic):** the IC-705 senses
  the mic PTT on the MIC conductor itself [C SM p81: J251 -> EP253 -> R263 2.2k (bias from Q252) / R265 2.2k -> Q251 2SA1832 -> MICPTT; the same
  node -> C252 1 uF -> IC251 RIN1]. Pressing / releasing the PTT is a full-scale step on the audio. The press falls into the 23U blank; the
  release reaches the DSP for >= 50 ms (fw release debounce MIC_DEB_OFF 50 ms, then the un-key) - E5D 1.000, E5C -18 dB and a click at the
  end of every over. The codec has no other gain stage that could clip (AK4951 ALC off, IVOL 0 dB, filters off: ICOM's list).
- Silent-mic key: residue +188..253 Hz at -71 dBm (-50 dBc). The limiter only reduces (gain = min(1, T / env), 0 dB at silence), the
  compressor is off (word 40 = 4007BDEF), the DSP has no 100 / 200 Hz frame artefact on a zero input (DFX_TXIF of a zero mic is exactly
  zero in every model run): it is audio on the mic line - 50 Hz harmonics (200 / 250 Hz) of the supply / mic bias - above the 100 Hz high
  pass. At 25 % mic gain it is about -68 dBFS at the codec (v20 scale).

### 9.2 IF-DSP 23W (dsp/src/tx.inc, board.inc, dsp_rx.asm, gen_tx_tables.py; radio file O705RX23W, crc32 c6077d6f, 111076 B)

- **Codec mic amp +12 dB** (IC251 02 = 04, 84 in the speaker-on list; 23U +18, ICOM +21): 6 dB more ADC headroom. **Make-up x 2.0**
  (+6.02 dB) in floating point on the DC-blocked sample, the first step of the mic term: the modulator drive is the 23U drive, mic gain 25 %
  unchanged. Float from the codec word to tx_alc; the only fixed-point conversion is DFX_TXIF after tx_alc's bound - no overflow is possible
  (txcheck gate: full-scale codec words x 2 x mic gain 255 x TX EQ +10 dB on all bands: |z| under the ceiling, E5F 1.0). VOX also gets the x 2.
- **Noise gate** (7E 07 tt ff, default on, -50 dBFS after the make-up): peak detector with a 20 ms decay; open >= -tt dBFS, closed below
  -(tt + 6) dBFS; gain 1.0 (exact) / -15 dB, opening tau 1 ms, closing tau 50 ms. Takes the silent-mic residue 15 dB down (-50 -> about
  -65 dBc) while speech (> -50 dBFS) is untouched.
- **Mic-release mute** (7E 07 bit 1): sent by the product at the RAW PTT release edge; the mic term ramps to 0 in 2 ms and stays 0; E5D is not
  updated while it is set; cleared by the next word without bit 1 (PTT bounce) and at every key.
- **TX equalizer** (7E 08): low shelf 200 Hz, peak 1 kHz Q 1, high shelf 2 kHz (RBJ; shelves S = 1 with f0 = the half-gain point), -10..+10 dB
  in 1 dB steps from build-time tables; on the mic term after the make-up and the gate, before the mic gain, the blank, ICOM's band pass, the
  limiter and the SSB low pass - the limiter (E5F 1.0) and the low pass (<= -40 dB at 3 kHz with the high shelf +10) still hold. Never the
  7E 02 03 test tone (bit for bit), 7E 02 01 / 02, USB MOD or CW.
- **RX equalizer** (7E 09, every variant): low shelf 200 Hz, peak 1 kHz, high shelf 2.5 kHz on the speaker / phones audio, after the USB AF
  tap (digi / decoders flat, bit for bit), receive only. Off or all 0 dB = not run (bit exact).
- Debug words E60 gate gain, E61 detector envelope (silence level), E62 RX << 16 | TX EQ words, E63 the 7E 07 word in effect.
- Cost: USB mic 1509 instructions per transmit frame, with gate + TX EQ +10 everywhere + RX EQ on 1553 (23U 1462; limit 2500);
  receiving with the RX EQ on 1217 instructions per frame (receive limit 1200 -> 1250 for the EQ: still 24 % of the 5120-cycle frame; the EQ section is written with parallel moves, 11 instructions a biquad).
- Expected levels (v20 -> v21, same voice, 25 %): E57 -19..-21 -> -25..-27 dBFS; E5D 1.000 -> about 0.05..0.1 (whistle) / 0.15..0.35 (speech);
  E5A unchanged (-16..-20 dBFS); E5C -18 dB -> a few dB on loud syllables only.

### 9.3 Product v21

- Every voice key-up sends `7E 07 tt ff` and `7E 08 hh ll` after `7E 06` (sequence: 7E 02 00 00 / 7E 02 03 00, 7E 06 mm bb, 7E 07 tt ff,
  7E 08 hh ll, then word 22, word 01, the key words, word 58); defaults 7E 06 05 18, 7E 07 32 01, 7E 08 29 4A (off: bit 15 = 0 with the stored
  gains). CW and TUNE send none of 7E 06..08. A change while keyed is sent at once.
- Gate: RT-core settings txgate (default on) and txgthr (default 50 = -50 dBFS after the x 2 make-up); console `tx gate on|off|<30..80>`;
  MENU > Equalizer > Mic noise gate (stored by the application as `micgate`).
- TX EQ: txeq "on,L,M,H" (default off, 0/0/0); console `tx eq <L> <M> <H>` (sets and turns on), `tx eq on|off`, `tx eq`; MENU > Equalizer
  (stored as eqtx, eqtxl, eqtxm, eqtxh). RX EQ: rxeq "on,L,M,H", console `rx eq <L> <M> <H>|on|off`; `7E 09` goes out at every receiver start
  when on and at once on a change (a change while the transmitter holds the IF-DSP is sent when it hands it back); stored as eqrx*.
  MENU > Equalizer is the 11th tile ("TX / RX, mic gate"): page 1 TX EQ (mic), TX low 200 Hz, TX mid 1 kHz, TX high 2 kHz, Mic noise gate;
  page 2 RX EQ (speaker), RX low 200 Hz, RX mid 1 kHz, RX high 2.5 kHz; -10..+10 dB in 1 dB steps. EEPROM settings only, EEP_WRITE_ENABLE=0
  in the radio image (RAM there).
- Mic-release mute: as soon as the RAW MICPTT line reads released while keyed by the mic in a voice mode (outside the 150 ms switching
  window, not with the test tone), the main loop sends `7E 07 tt (ff|2)` (emulator: < 8 ms after the release, well before the 50 ms debounce
  and the un-key); a bounce back to pressed sends `7E 07 tt ff`. Logged once per over ("tx: mic PTT line released (raw): mic muted in the
  IF-DSP (7E 07 32 03) ahead of the un-key").
- `tx status` / the un-key log: `gate ON thr -50 dBFS (E63 3201): gain x dB (E60), detector y dBFS (E61); EQ TX .. RX .. (E62); release mute N`.

### 9.4 CW element timing (fw-tx/breakin)

- Root cause: the keyer stamped its edges in the 1 kHz tick, but the key words went out only when the main loop called `tx_cw_pump`
  (main/firmware/rtcore/tx.c); those calls were 2..9 ms apart (UI drawing, the rest of `tx_poll`), so every element got a random 0..10 ms error (v20 at
  start offset 0: 61.1 / 60.1 / 59.3 / 62.1 / **70.3** / 58.4 ms). Not CW code that changed in v20 - the bigger image only moved the phase.
- Fix: the 1 kHz interrupt sends the key word itself on the tick the edge is due (`tx_irq` -> `cw_pump(1)`, break-in delay included), unless
  the main loop is inside its own IF-DSP link exchange (`tx_link_main`), a reply is pending (HSK0) or the key-up is not complete; then the
  main-loop pump sends it as before. A race found by the new sweep (the 200 ms refresh re-sending a stale key-down word after the
  interrupt's key-up) is closed (`put_w00key()`). `tx status`: "CW keys n (m by the timer)".
- Tests: breakin / cw_keying tightened from 60 +- 10 ms (mean +- 3) to 60 +- 3.5 ms (mean +- 1); new fw-tx/breakin_sweep: overs at start
  offsets 5 / 13 / 29 / 37 / 50 / 71 / 97 ms, every element / space, the 300 +- 30 ms un-key and the return to ARMED: elements 58.2..62.7 ms.
  The remaining +-3 ms is the emulator's (the rig takes the interrupt only between execution chunks); on the radio the tick is taken within
  microseconds, so the firmware is inside its 1 ms tick there. docs/CW_KEYER.md section 6.

## 10. v22 (2026-12-14): IF-DSP 23Y - adaptive start-of-key blank, MICBS held while TX is enabled in a voice mode, gate monitor read fix, EQ start words, transmit monitor on the scope

### 10.1 Why (radio v21, USB 7.074 MHz 10 %, owner whistling, Siglent RBW 30 Hz)

| Blank | E5D | Limiter max reduction (E5C) | Whistle | 0 Hz | Opposite side band | 2nd harmonic |
|---|---|---|---|---|---|---|
| 50 ms (v21 default) | 1.000 | -22 dB | -28.2 dBm | -35 dBc | -56 dBc | -55 dBc |
| 200 ms (`tx blank 200`) | 0.366 | -15.7 dB | -22.4 dBm (+6 dB) | -48 dBc | -68 dBc | -61 dBc |

- A console `tx key` with nobody at the microphone also gave E5D 0.999 after the 50 ms blank: the codec input after the key-up is out of
  range for well over 50 ms; the 23S limiter (300 ms release) then pumps - the 0 Hz / opposite side band products and ~6 dB of talk power.
- **What MICBS is** [C SM p81, crops `tools/smview.sh crop 81 640 100 260 110 600` and `crop 81 860 100 250 130 500`]: MICBS (IC111 DA4,
  "From MAIN UNIT 1/8") -> R268 47 k -> IC261 NJM2831F09 CTRL (pin 1); IC261 VIN from VCC / VIN through D261 / D262; VOUT (pin 4) ->
  R269 47 R / Q262 / Q261 2SAR502UB (a current-limited pass stage, R270 47 k) -> D264 -> **EP252 -> J251 contact 5 = the microphone's
  SUPPLY contact** (C262 22 uF, C263 1 nF), which is also fed from 3R3V through R266 470 R and D263 (stand-by) and from the CTRL node
  through D265. The MIC conductor (EP253 -> J251 contact 3) gets its bias from **3R3V** -> R261 100 R (C251 100 uF) -> Q252 2SA1832
  base-emitter -> R263 2.2 k, and the PTT detector Q251 2SA1832 is fed from the same R261 node through R262 2.2 k (C270 100 uF), its base
  through R265 2.2 k from the MIC conductor, collector -> MICPTT (R264 47 k). So **MICBS is not the mic bias and the PTT detection does not
  need it** (the product reads the mic PTT in receive with MICBS 0). Stock (705-qemu tx_jacks.md / FINDINGS.md): MICBS 0 in receive,
  255 in TX (FUN_2011b538, st+0x360). Switching it at the key steps the supply contact of the microphone; with an electret / amplifier
  microphone that step reaches IC251 RIN1 through the microphone and C252 1 uF - the key-up transient.

### 10.2 IF-DSP 23Y (dsp/src/tx.inc, scope.inc, board.inc, iq_hook.h; tools/txcheck.py, cosim.py)

- **Adaptive blank** (`7E 06 mm bb`, mm bit 7; the default before any 7E 06 and the product's word `7E 06 82 18`): the DC-blocked mic
  term stays 0 after the key until the codec input has SETTLED: |raw - DC0| < 0.5 and |DC-blocked| < 0.5 of the codec word (-6 dBFS: no
  clipping, no edge; voice at +12 dB MGAIN peaks at <= 0.35) for 10 ms in a row, at least 20 ms (mm bits 6..0 x 10 ms, at least 2), at
  most 250 ms; then the 23U 10 ms rise. DC0 = the raw mean E56 at the key (the codec's own DC; C252 couples the microphone AC). With
  bit 7 clear the 23U fixed blank runs through the same code (bit for bit the 23U RF in the txcheck blank cases).
- **At the end of the blank** (both kinds): the limiter envelope / hold / gain / lowest gain from rest (E5C counts from there: nothing
  from before the end can hold the gain down) and the DC block's output state 0 (its input state stays: no step).
- A `7E 06` while transmitting changes the configuration from the next key (23U changed BLKZ / BLKE at once: `tx blank 100` sent while
  keyed blanked the running over again for 40 ms).
- **Equalizer start words** 0x294A (off, 0 / 0 / 0 dB) for TX and RX in every image: 23W started them at 0 (index 0 = -10 dB in every
  field) and the fw sends 7E 09 only when the RX EQ is on - `tx status` showed "RX off -10/-10/-10 dB" (cosmetic: off = not run).
- **Gate check**: the gate cannot attenuate a loud signal - the detector is updated before the gain, it opens at >= -tt dBFS with a 1 ms
  time constant and the open gain is exactly 1.0. txcheck gate (new case): a -30 dBFS whistle in two bursts with a 190 ms pause - gate on
  = gate off in every 5 ms block from 20 ms after each onset (worst 0.000 dB); a snapshot in the burst: E60 1.0, E61 -30.2 dBFS; a
  snapshot 166 ms into the pause: E60 -11.3 dB with E61 -103 dBFS (closing). The radio's "-10.2 dB at -18 dBFS" was two readings from
  different moments: v21 read E61 only on every 2nd 200 ms poll. Fixed in the fw (10.3).
- **Transmit monitor on the panorama** (scope.inc `sc_tap`, tx.inc `tz_nc`): while TXST = 2 the narrow panorama (spans 0..3) takes z =
  I + jQ as written to DFX_TXIF (after the after-modulator limiter, ramp, 7E 05, conjugation; USB at +f as DFR_RXIF), x 1/32 (-30.1 dB:
  PEP ceiling at -41.6 dBFS = bin 237 under the 255 clip), same decimation / window / FFT / bins (bin 120 = the carrier = the dial);
  frame flag bit 3. The wide spans 4..8 are fed by the FPGA's own scope link (SPORT3 A) - they cannot carry the DSP's signal; unchanged.
  No frame is announced while an identity / 7E / debug answer waits (LK_IDCNT): the transmitter's debug reads get their answers first.
- Debug words: **E64** blank used in this key (frames, bit 30 adaptive, bit 31 ended by the 250 ms maximum; 0 while blanking), **E65**
  largest |raw - DC0| during the blank (the key-up transient), **E66** panorama samples taken from the transmit output.
- 7E 02 03 test tone: DFX_TXIF bit for bit as 23Q / 23S / 23U / 23W (txcheck limiter sha256, USB / LSB / AM / FM).
- Cost: USB mic 1512 instructions per transmit frame (23W 1509), with the panorama at 30 frames/s on the transmit output 1747 (worst
  transmit case; limit 2500); receiving 1181 (1217 with the RX EQ; limit 1250).
- Model results (txcheck blank): bias step 4 FS (clipped) x exp(-t / 60 ms) from the key with a -26 dBFS voice tone: adaptive blank 136.9 ms,
  E5D 0.43 after it (no clipping), E5C 1.0 (no pumping), the tone at its level 20 ms after the blank (0.0 dB); the fixed 50 ms blank on the
  same input: E5D 1.000 (the radio's picture). tau 400 ms: ended by the 250 ms maximum (E64 bit 31). First syllable 30 ms after the key
  (no transient): the RF starts with it exactly as without any blank (zero run +2 frames), level 0.0 dB; the fixed 200 ms blank loses
  170 ms of it. Settled from the key: 20 ms (the minimum).

### 10.3 Product v22

- **MICBS held**: 255 whenever TX is enabled with the receiver in a voice mode (USB / LSB / AM / FM; micbs_poll, at most every 200 ms) - in
  receive a short loan of the RF / PA bus (rfp_lend,
  IC111 channel 4 only, POCV / DRIV / ICCV stay 0, rfp_resume) - and across the overs (key-up and give-back write 255 to channel 4, never
  0); 0 when TX is disabled, the receiver is in CW / RTTY / ..., TUNE is armed (and for a CW / TUNE key-up, as stock); the PTT line is not
  judged for 150 ms after a switch (mic_blank). The application arms right before every key (tx_start), so holding it from the ARM would
  still have switched it a few ms before the first key. Log "tx: MICBS 255 in receive (...)".
- `txblank` = `auto` (default: 7E 06 82 18, minimum 20 ms) or a fixed 0..200 ms (7E 06 mm 18 as v20 / v21); console `tx blank auto|<ms>`.
- Monitor: E60 and E61 read in the same poll; new line in `tx status` / the un-key log: "blank used x ms adaptive|fixed[, ended by the
  250 ms max] (E64; tx blank ...), key-up transient y FS (E65); MICBS held (TX enabled, voice mode) | 0 / switched at the key; TX scope frames n".
- **Scope during TX**: with the panorama open (application `scopeauto` / SCOPE screen) on a narrow span, a voice key-up is followed by
  the 6C word again (rx_scope_tx); tx_poll forwards the frames to the scope ring as rx_poll does in receive (2D spectrum, waterfall, 3D);
  before the un-key words 6C 00, after it the receiver's stream as before. Debug reads (dbg_val, the TXERR poll) read a frame header that
  comes first (ifd_is_scope_hdr / ifd_reply) and then their answer. CW / TUNE / wide spans: the scope stays closed while keyed (CW: the key
  words leave from the 1 kHz interrupt, a frame on the link would delay them).
- Tests (fw-tx): new micbs_hold (TX enable in USB, not armed: only IC111 channel 4 = 255 in receive; two overs without a 0; CW receive /
  CW key / TUNE armed / TX disabled -> 0), txscope (receive: station bin 135, flag clear; `tx key 3 tone`: frames with flag 3, peak bin 125 = carrier + 1 kHz, the
  application's waterfall line too; after the un-key the receiver's frames, same level); txbw / gate_eq updated for 7E 06 82 18, the E64 /
  E65 line, `tx blank auto`. Rig: emu/diag/rig.py + test_m_tx.TxBus accept a DMSTB word in receive only on a board that opts in
  (fw-tx `rx_micbs_ok`) and only for channel 4.

## 11. 20261221v82: the IF notch 37-50 MHz, PA protection, Po per band row, bias by hand

Radio 2026-12-20, fw v80, 13.0 V, TUNE 100 %, radio -> 50 dB pad -> Siglent (out/txtable_v80_100.txt, out/tx4m_v80_a/b.txt; pad path
loss 50.1..50.8 dB, out/pad_path_hp_2026-12-20.txt).

### 11.1 37 .. 50 MHz: no usable drive filter (blocked)
32 MHz 8.18 W, 36 MHz 3.15 W, 40 MHz 0.00 W (Id 310 mA = idle), 45 MHz 0.01 W, 50.1 MHz 7.91 W. The band table (ICOM's data, tx_tab.c)
selects TXF1S "TXf:25~49.99MHz" for rows 19..22 (30..50 MHz) and TXF2S "TXf:50~470MHz" from row 23 - no row error. The component values
on SM p.91 (RF UNIT 3/3, IC441 / IC442 NJG1650HB6) show why: TXF1S = C444 120p, L445 0.27u, C439 120p, C445 100p, L441 0.15u || C446
100p (trap 41.1 MHz), C447 220p, L442 0.22u || C448 39p (trap 54.3 MHz), C449 120p; TXF2S = C451 82p, L443 0.27u + C452 56p to ground
(41.0 MHz), C453 39p, L444 0.18u + C454 180p to ground (28.0 MHz), C455 47p. A 50-ohm ladder model: TXF1S -3 dB at 33 MHz, -15 dB at 36,
-20 dB at 37, < -40 dB from 40 MHz; TXF2S -11 dB at 45, -3 dB at 47 MHz. Both filters put a zero on the 38.85 MHz IF (the TX mixer's IF
leak) - a carrier near the IF cannot pass. ICOM's stock radio does not transmit there. So `o705_notxf_of()` (api/o705api.h) also covers
37.000 .. 49.999999 MHz: class 2, refused for every source with "TX blocked: no TX filter for <f> MHz (37-50 MHz: the drive filters notch
the 38.85 MHz IF, SM p.91; 0 W measured at 40 / 45 MHz)". 33..37 MHz stays allowed (36 MHz: the APC makes up most of the filter loss).
Test fw-tx/nofilter_if.

### 11.2 PA protection (rtcore/tx.c `P`, cap4m, pa_fold)
Id at 100 %: 50.1 MHz 1783 mA (7.91 W); 60 / 62 MHz >= 3003 mA (IDL 2343 = the 3 A cut) for 7.55 / 4.97 W; 64 MHz 2605 mA (3.33 W);
66 MHz 2473 (2.21 W); 68 MHz 1765 (1.48 W); 70 MHz 1388 (0.90 W). Output falls while Id rises: the PA works into the 4 m low pass L7
"50M/70M (33~75MHz)" (PA-A UNIT p.92, a single low pass for both 6 m and 4 m, labelled for 33..75 MHz: an elliptic low pass between the relays RL661 / RL662 - series L661 LA-247 || C677 5p, L662 LA-676 || C669 + C670 15p + 15p, L663 LA-246 || C673 + C674 12p + 7p, shunt C665 + C676 22p + 22p, C668 56p, C671 + C672 56p + 56p, C675 + C678 33p + 27p (the inductances are part codes, not values); likely cause (not measured: no load-pull) - not a 70 MHz
tuned network; the PA's output match is the 50 MHz one, and the load the PA sees moves away from it towards 60..66 MHz).
- 4 m cap (band row 24 only): Id ~ 310 mA + k(f) sqrt(P) fitted to each 100 % point gives P(1.9 A) = 2.6 / 1.7 / 1.6 / 1.2 W at 60 / 62 /
  64 / 66 MHz; with the power per % of out/tx4m_v80_a.txt: 30 % at 60 MHz, 25 % at 62..66 MHz, linear to 50 % at 68 MHz, 50 % to 69.99 MHz (v82: 68 MHz tripped the Id guard, 2850 mA), none above
  (70.0..70.3 MHz: not capped). The ON log line gives the capped power; "tx: PA protection: power N % -> M %"; EV_TX_STATE flag
  O705_TXF_PAPROT (the application: "TX power limited: PA protection").
- Drain current guard (every band): Id >= 2.6 A (IDL 2028) for 200 ms without a break (100 samples of the 1 kHz interrupt) -> the main
  loop sets the power to 3/4 (min 10 %), logged, O705_TXF_PAPROT; the fold holds for later key-ups until the TX frequency moves > 1 MHz.
  At 10 % already: un-keyed with reason PA current. The 3 A cut (IDL 2340, 3 samples) is unchanged. Tests fw-tx/4m_cap, fw-tx/id_fold.

### 11.3 Po meter per band row
Factor = Siglent / (radio Po + 0.05 W) (the meter cuts to 0.1 W), linear between the points of a row, the end points held to the row's
edges; display only (EV_METER Po, `tx status` "Po x W (raw y W x k)"); the APC and SWR use the raw FORL; the calibration block is not
touched. Row 18 (26-30 MHz): 28.0 / 29.6 MHz 1.304. Row 19 (30-33): 32 MHz 1.288. Row 20 (33-37 usable): 36 MHz 1.189. Row 23 (50-60):
50.1 MHz 1.310 (v82: 0.925 of 12-20 was an outlier; 2026-12-21 raw 6.1 / 6.2 / 5.6 W for 7.98 W), 54 MHz 1.316, 57 MHz 1.368. Row 24 (60-74.8; v83, measured on v82 with tbl4m and the caps): 60 1.38, 62 1.42, 64 1.24, 66 1.33, 68 1.39, 70.0-70.3 MHz 0.95. Other rows:
1.000. Measured at ~8 W (100 %); at low power the detector's error may differ. Test fw-tx/po_corr.

**20261222v94: the table from every existing paired measurement** (out/txtable_v80_100.txt 12-20; txtable_v81tx_100.txt, txtable_v82_100.txt
12-21; factor = Siglent / (raw radio Po + 0.05 W), the repeats averaged; drive on rows 18-23 identical in the three runs):

| row | MHz | runs (factor) | table |
|---|---|---|---|
| 18 (26-30) | 28.0 / 29.6 | 1.304, 1.315 / 1.304, 1.402 | 1.310 / 1.353 |
| 19 (30-33) | 32.0 | 1.288, 1.340 | 1.314 |
| 20 (33-40, usable to 37) | 36.0 | 1.189, 1.267 | 1.228 |
| 23 (50-60) | 50.1 / 54 / 57 | 1.298, 1.322 (12-20: 8.5 W outlier left out) / 1.316, 1.423 / 1.368, 1.334, 1.404 | 1.310 / 1.369 / 1.368 |
| 24 (60-74.8) | 60..70 | one run with tbl4m and the caps (v83) | unchanged (1.38 1.42 1.24 1.33 1.39 0.95) |
| 21, 22 (40-50) | - | 0 W: no TX filter, TX refused | no data, x1.000 |
| 0-17, 25-28 (HF below 26 MHz, 2 m, 70 cm) | - | NO paired measurement (only dBm-at-Siglent sweeps at 25 % of the diag era without the radio's own Po, and carrier-frequency runs without a recorded power) | no data, x1.000 |

A row without data stays uncorrected. The correction is display only (the Po meter, `tx status`); the drive words, the APC target, the 4 m cap
(60-69.99 MHz) and every PA guard (Id fold, 3 A cut, Vd limits) are untouched, so a factor cannot raise the output above what the calibration
or a safety limit allows (test fw-tx/po_table: POCV / DRIV identical to v93). `tx pocorr` lists the coverage. Rows with no data need a TX
session into the Siglent through the 50 dB pad, with the owner present (procedure in docs/STATUS.md, v94 entry).

**20261222v98: every TX row measured on this radio** (2026-12-22, fw v97, radio ANT -> 50 dB pad -> Siglent SVA1032X, path loss of
out/pad_path_hp_2026-12-20.txt, lab supply 13.0 V, TUNE 3 s with the PA cold (THML 117-130), `tx status` read 1.6 s into the key; raw data
out/po_v98_siglent.txt). The v94 table above is replaced. Its source runs read `tx status` after the un-key ("last values"), and today it
showed 28.5 MHz 6.4 W for 9.10 W and 70.2 MHz 0.2 W for 0.87 W.

- The radio's detector error depends on the power: on most HF rows it reads about 25 % low at 1 W but 40-55 % low at 9 W. So each point has
  two anchors, the factor at 10 % (k_lo at raw r_lo) and at 100 % (k_hi at raw r_hi). Between them the factor is linear in the raw power,
  outside them it is held. Between the points of a row it is linear in frequency, and the end points are held to the row's edges.
- Factor = Siglent W / raw W. The raw value is recomputed from the logged FORL over this radio's calibration Po points (`tx cal`, the exact
  po_mw()), not from the 0.1 W display. The v94 rule "+ 0.05 W" is no longer needed.

| row | MHz | raw 10 % -> Siglent | k_lo | raw 100 % -> Siglent | k_hi | Id 100 % |
|---|---|---|---|---|---|---|
| 0 | 0.475 (630 m, carrier only) | 0.037 -> 0.88 W | 23.865 | 0.343 -> 7.65 W | 22.303 | 604 mA |
| 1 | 1.85 | 0.564 -> 0.72 | 1.273 | 4.290 -> 8.85 | 2.063 | 1379 |
| 2 | 2.5 | 0.702 -> 0.54 | 0.769 | 6.326 -> 6.64 | 1.049 | 1944 |
| 3 | 3.7 | 0.660 -> 0.77 | 1.165 | 5.822 -> 8.69 | 1.493 | 1779 |
| 4 | 5.36 | 0.681 -> 0.80 | 1.181 | 5.738 -> 8.95 | 1.560 | 1678 |
| 5 | 6.5 | 0.936 -> 0.86 | 0.922 | 9.748 -> 9.23 | 0.946 | 2338 |
| 6 | 7.1 | 0.622 -> 0.83 | 1.331 | 5.140 -> 9.08 | 1.766 | 1581 |
| 7 | 7.6 | 0.803 -> 0.60 | 0.747 | 6.594 -> 7.33 | 1.111 | 1732 |
| 8 | 10.1 | 0.644 -> 0.81 | 1.262 | 5.207 -> 8.97 | 1.723 | 1405 |
| 9 | 12.5 | 0.947 -> 0.88 | 0.926 | 8.742 -> 9.23 | 1.055 | 2142 |
| 10 | 14.2 | 0.713 -> 0.85 | 1.194 | 5.117 -> 9.06 | 1.771 | 1400 |
| 11 | 14.6 | 0.803 -> 0.86 | 1.072 | 6.225 -> 9.16 | 1.472 | 1616 |
| 12 | 18.1 | 0.660 -> 0.85 | 1.286 | 4.976 -> 9.20 | 1.850 | 1690 |
| 13 | 20.5 | 0.697 -> 0.90 | 1.284 | 5.688 -> 9.55 | 1.679 | 1538 |
| 14 | 21.2 | 0.617 -> 0.86 | 1.399 | 4.785 -> 9.27 | 1.937 | 1393 |
| 15 | 21.7 | 0.654 -> 0.88 | 1.341 | 5.386 -> 9.40 | 1.745 | 1476 |
| 16 | 24.9 | 0.559 -> 0.87 | 1.547 | 4.358 -> 9.40 | 2.156 | 1516 |
| 17 | 25.5 | 0.936 -> 0.89 | 0.948 | 8.758 -> 9.46 | 1.080 | 2119 |
| 18 | 28.0 / 28.5 / 29.6 | 0.676 / 0.590 / 0.553 -> 0.86 / 0.84 / 0.84 | 1.265 / 1.417 / 1.524 | 5.847 / 4.908 / 4.545 -> 9.29 / 9.10 / 9.23 | 1.589 / 1.854 / 2.030 | 1734 / 1607 / 1476 |
| 19 | 32.0 | 0.963 -> 0.89 | 0.927 | 9.916 -> 9.25 | 0.933 | **2441** (one key) |
| 20 | 36.0 | 0.208 -> 0.65 | 3.106 | 0.676 -> 3.18 | 4.700 | 541 |
| 23 | 50.2 / 54 / 57 | 0.889 / 0.839 / 0.617 -> 0.80 / 0.80 / 0.79 | 0.900 / 0.956 / 1.287 | 6.527 / 6.669 / 5.017 -> 8.73 / 8.81 / 8.83 | 1.338 / 1.321 / 1.760 | 1542 / 1681 / 1697 |
| 24 | 60 / 62 / 64 / 66 / 68 / 70.2 (4 m cap: 30 / 25 / 25 / 25 / 50 / 100 %) | 0.401 / 0.288 / 0.178 / 0.104 / 0.067 / 0.053 | 1.910 / 2.611 / 3.994 / 4.067 / 3.851 / 3.245 | 0.986 / 0.564 / 0.348 / 0.212 / 0.226 / 0.225 -> 2.42 / 2.01 / 1.77 / 0.91 / 0.91 / 0.87 | 2.449 / 3.562 / 5.075 / 4.283 / 4.013 / 3.858 | 989 / 897 / 807 / 707 / 777 / 748 |
| 27 | 144.2 | 0.485 -> 0.69 | 1.427 | 5.352 -> 8.81 | 1.646 | 1827 |
| 28 | 432.2 | 0.801 -> 0.78 | 0.978 | 7.885 -> 8.87 | 1.125 | 1878 (SWR 1.23) |
| 21, 22, 25, 26 | 40 / 45 (TX refused), 74.8-108, airband (TX blocked by default) | - | no data, x1.000 | | | |

Limits:
- The points were taken with 3 s keys on a cold PA. After long keying (THML ~150) the 12-20 / 12-21 runs saw about 8 W where today shows about
  9 W, so the meter may read a few % high on a hot PA.
- 4 m and 36 MHz have large factors because their detector readings are tiny (0.05-1 W raw). The raw power there resolves in steps of about
  3-4 mW (one FORL count), so the shown value is good to about 5 %, not 1 %.
- The display is still truncated to 0.1 W.
- 630 m has no low-pass below 1.8 MHz (5.2): 2f -8.2 dBc, 3f -19.8, 4f -23.3, 5f -33.9 dBc at 100 %. The factor covers the carrier only.

`tx pocorr` lists each point as x<k_lo>/<k_hi>. The correction is display only: the drive words, APC, 4 m cap, Id guard and SWR use the raw
FORL. The tests are fw-tx/po_corr (the factor at 10 % / 100 % within the anchors, Po = raw x factor) and fw-tx/po_table (coverage, factor
range 0.7 .. 5.5, 630 m up to 25, POCV / DRIV the same as v93).

### 11.4 Bias by hand: `tx bias`, `tx idle` (RAM only)
SM p.23 (5-3 IDLING ADJUSTMENT): "VDL IDL SET" (reference, receive); for HF, 50M, VHF, UHF the FINAL ID SET / FINAL IDV items are set
by the radio itself ("Automatically transmits", touch [SET]); the DRIVER IDV is entered: HF DRIVER ID = value "00", note the current
(reference), then the value at which the current is 60 mA (+-5 mA) higher; 50M DRIVER IDV "EA", VHF "EE", UHF "EA"; every 70M item
"Touch [v] to skip". The target of the automatic FINAL IDV is not in the manual. This radio's group 2 FIDV / DIDV 189 / 234 were copied by
the owner from group 1 (6 m); the Po points, power curve and drive bytes of group 2 are still the ROM default.
`tx bias <g> <fidv> <didv>` / `tx bias <g> off` / `tx bias` (list): FIDV / DIDV of cal group g for the next key-ups, and at once while
keyed in that group; 0..255 (ICOM's adjust value 00..FF). `tx idle <1..10 s>`: TUNE with no drive (DRIV 0, POCV 0, IF-DSP output 60 dB
down), the mean drain current from 300 ms after the key is logged at the un-key ("tx: idle: Id N mA ...", also `tx idle`); Id >= 1.5 A
in idle un-keys. The bias is DC: the idling current at a given FIDV / DIDV does not depend on the carrier frequency (the same Q945 / Q931
serve 50 and 70 MHz) - an equal idling current at 70 MHz means the 50M values. Test fw-tx/idle_bias.

## 12. 20261225v50 (GitHub issue 12): IF-DSP 27E - CESSB, Controlled Envelope SSB

Off by default, can be switched on: MENU > Receiver > CESSB (stored as `cessb`) and CESSB level (`cessblvl`, 1..12 dB, default 6),
right after TX bandwidth; the RT-core's `txcessb` / `txcessbl` (RAM), console `tx cessb on|off|<1..12>`. Voice USB / LSB with the
microphone only.

### 12.1 Why (BG7JAF's request, issue 12)

The IC-705 is a QRP radio (10 W on DC, 5 W on the battery); on SSB, readability is set by the MEAN talk power, the PA by the PEP. The
default chain reaches clean SSB by leaving headroom unused: the 23S peak limiter (`tr_cta`) holds the audio peaks 4 dB under the SSB
ceiling so that the after-modulator limiter `tx_alc` never acts (E5F 1.0); the speech compressor (word 40) is off in every mode. CESSB
gets the headroom back without clipping: the complex envelope after the Hilbert modulator is shaped by a smooth, look-ahead gain.

### 12.2 IF-DSP 27E (dsp/src/cessb.inc; tx.inc, board.inc, apath.inc one instruction each; gen_tx_tables.py TXCSH; radio file O705RX27E, crc32 8710a103, 134992 B)

- The stage sits between the Hilbert pair and `tx_alc` (dsp/CONTRACT.md 7.3): a 136-frame (2.83 ms) look-ahead delay on I and Q; per
  block of 8 frames the bound C / max |z| (C = 0.9999 x the SSB ceiling 0.37733); an erosion over 16 block points (2.67 ms) and a 16-tap
  Hann smoothing of it; the gain ramps linearly between the points. The bound holds at every sample by construction (every term of a gain
  point is at most the bound of both blocks next to it): no overshoot, no clipping, and no feedback loop (a steady tone gets a constant
  gain). `tx_alc` stays behind it as the last-resort backstop and never acts with CESSB (E5F 1.0 in every stress case).
- While CESSB runs, the 23S limiter's SSB target is raised by the level (6 dB: +2 dB over the ceiling instead of -4 dB under it), slewed
  over 10 ms; the word-22 band pass and the 23U 2.1 / 2.4 kHz low pass stay ahead of the Hilbert pair, so the occupied bandwidth stays the
  TX bandwidth's.
- Never in USB-D / LSB-D (the DSP also checks word 00 bit 1 = the voice word), CW, AM, FM, RTTY, DV, TUNE, `7E 02 01 / 02 / 03` (the
  stream, the IQ source, the test tones). With CESSB off the output is that of 27C bit for bit.
- `7E 0E mm dd` while transmitting: the level at once (slewed), on / off from the next key (no jump of the delayed signal within an over).
- Readbacks E000007F (gain now), E0000080 (the lowest gain since the key), E0000081 (80000000 | running << 9 | on << 8 | level).
- Every key (CESSB or not): 4 zero frames in the speaker ring instead of 3 (25K SPK_PRE): the 60 % stall case of `cosim txpoll` ran
  SPORT2 B dry once with the longer boot stream (27C with 400 words of padding does the same), and with FS_BOTH that frame of DFX_TXIF
  went out as 0. +20.8 us of speaker latency while transmitting; DFX_TXIF unchanged.
- Model results (dsp/tools/txcheck.py group `cessb`, hts1a speech at -20 dBFS RMS, mic gain 25 %): +5.3 dB mean power at the same PEP
  ceiling at the default level (+2.9 / +6.9 / +8.2 dB at 3 / 9 / 12 dB), the peak-to-average ratio 12.2 -> 8.5 dB; max |z| 0.26443 against
  the ceiling 0.26446 (x full drive) under every stress stimulus; speech beyond +3 kHz -79.6 dB re in band (default chain -89.2 dB), worst
  2048-frame window beyond +-3 kHz -73.2 dBc (-77.4 dBc), opposite side band -63.1 dB (-66.8 dB); at 12 dB -74.1 / -67.5 / -55.2 dB.

### 12.3 Product 20261225v50

- Every voice key-up sends `7E 0E mm dd` after `7E 08` (sequence: 7E 02 00 00, 7E 06, 7E 07, 7E 08, 7E 0E, word 22, word 01, the key
  words, word 58); bit 0 only in USB / LSB with the microphone (AM / FM, the data modes, the test tone and the CPU's transmit stream: bit 0
  clear). A change while keyed is sent at once. CW / TUNE send no 7E 0E.
- `tx status`: "CESSB ON, level 6 dB (txcessb / txcessbl; 7E 0E 01 06, voice USB / LSB only); IF-DSP RUNNING this key, on, 6 dB (E81):
  gain now -x.xx dB (E7F), max reduction -y.yy dB since the key (E80)" (read on demand, not in the keyed monitor batch).
- The transmit pair is OWN22AT + 27E (rtcore/tx.c DSP_T_CRC 8710a103, rtcore/images.c, images.S, MANIFEST).
- Radio verification (the owner's procedure, NOT done yet): first into the 50 W 30 dB pad and the Siglent at minimum power with
  `tx enable` on - two-tone and recorded speech, peak against average, the spectrum mask against CESSB off at the same PEP; then the
  talk-power gain at 5 W battery and 10 W DC; only then a supervised on-air comparison.
