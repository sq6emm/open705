# Birdies and wide-scope artefacts (2026-12-09, desk analysis; no radio access)

Inputs:
- `out/radio2/shots/wide500_08K.png` and `wide2M_08K.png` (OWN15 + IF-DSP 22B);
- `out/radio2/sensgrid_preon.txt` (10 dB-SINAD grid, PRE on).

The FPGA clocks in OWN15 (all derived from the 64.512 MHz TCXO):

| Clock | Frequency |
|---|---|
| clk_sys | 64.512 MHz |
| MCLK (PLL) | 12.288 MHz |
| BCLK | 3.072 MHz |
| FRM | 48 kHz |
| DCCLK1_P/N, since 1364aedf | clk / 54 = 1.194667 MHz |
| DCCLK2_P/N, since 1364aedf | clk / 21 = 3.072000 MHz |

## 1. Extra peaks in the code-8 scope (dial 7.074 MHz, tone 7.174 MHz)

**Observed.** Besides the tone at +100 kHz, there are peaks at about -0.92 MHz and +2.15 MHz. The
display shows the full fs = 6.4512 MHz on 480 px, 13.44 kHz/px: x ≈ 172 is -914 kHz, x ≈ 400 is
+2150 kHz.

**What the code-8 path can produce from the single +100 kHz tone:**
- **No mirror image.** The mixer is complex: NCO cos and sin from one table, both rails in the
  same arithmetic. The simulated image rejection is ≥ 99.5 dB at ±301 kHz
  (`fpga/sim/test_scope_wide.py`).
- **The negative-frequency part of the real ADC signal**, at -(7.174 + 7.074) = -14.248 MHz after
  the mixer, folds through the decimation by 10 to -14.248 + 2 × 6.4512 = **-1.346 MHz**.
  - The CIC5/10 attenuates it to 7.8e-6, i.e. **about -102 dB**.
  - So an image of the +100 kHz tone would sit at -1.35 MHz, about 100 dB down. It is not at
    -0.92 MHz, and it would not be visible.
- **NCO / CIC artefacts** would move with the tone and with the dial. These peaks do not depend
  on the tone.

**What they are: real birdies, harmonics of 3.072 MHz.**
- 2 × 3.072 = 6.144 MHz, which is -0.930 MHz from 7.074.
- 3 × 3.072 = 9.216 MHz, which is +2.142 MHz.
- Both match the screen within one pixel, and their spacing (3.07 MHz) is the fundamental.

Two FPGA nets run at exactly 3.072 MHz: BCLK and **DCCLK2** (the TPS62300 sync clocks for IC41
3R3V, IC201 1R2V, IC501 1R8V, IC502 1R0V). The 4th-pass radio run (before DC-DC sync existed;
STATUS "3.072 / 6.144 MHz all 0") read S0 on 3.072 / 6.144 MHz with BCLK running. **The likely
source is the DC-DC switching at the forced 3.072 MHz**, which became the default in 1364aedf.

Expected by the same reasoning but not reported: the DCCLK1 comb at k × 1.194667 MHz.
- In the code-8 window at 7.074 MHz: 5.973 (-1.101 MHz), **7.168 (+94 kHz, right beside the
  test tone)** and 8.363 MHz (+1.289 MHz).

**Discriminating test (no FPGA rebuild; the guarded diag `fpga dcdc` sends A7):**

| A7 word | DCCLK2 | Peaks expected at | Meaning if the peaks move there |
|---|---|---|---|
| `A7 55 36 16` | / 22 = 2.932 MHz | 5.865 / 8.797 MHz (-1.209 / +1.723) | DCCLK2 / DC-DC is the source |
| `A7 AA 00 00` | free-running forced PWM | peaks smear or move | DC-DC is the source |

If the peaks stay where they are, BCLK is the source.

## 2. Sensitivity grid: the bad points are combs of non-FPGA clocks

The grid steps 1 MHz everywhere, so "on integer MHz" is the grid itself. What matters is which
points are bad. Values are 10 dB-SINAD sensitivity; normal is -121..-128 dBm.

| Family | Bad points (dBm) | Candidate source |
|---|---|---|
| **Odd multiples of 10 MHz** (10 mod 20) | 70 (-109.8), 90 (-114.3), 110 (-107.3), 130 (-112.4), 150 (-109.1), 170 (-109.7), 190 (-105.9), 410 (-112.1), 430 (-108.6), 450 (-114.1), 470 (-115.8) | A **10 MHz square wave** (odd harmonics only). No FPGA clock is 10.000 MHz. Candidates on the CPU side: an LCD dot clock or an SD/SPI clock of the RZ/A1H. The CPU's P1 clock is 64 MHz (48 MHz × 8 / 6, HW_FACTS) and it derives its peripheral clocks from that. |
| **Multiples of 12 MHz** | 48 (-113.8), 60 (-109.4), 72 (-108.9), 84 (-120.1), 96 (-125.9), 144 (-123.7), 156 (-125.4), 168 (-125.2), 192 (-119.1) | A 12 MHz clock (USB audio PCM2901, or the CPU's 12 MHz), or **X701 48 MHz** (CPU USB crystal, SM p85 / p10) for the multiples of 48 |
| **432.000 MHz, -72 dBm** (432.174 is -124.7) | 432 = 9 × 48 = 36 × 12 = 6 × 72 | the 48 MHz crystal family. A single, very strong line, exact to within the audio passband. |
| 66..74 MHz shoulder (-112..-117) | 66, 67, 68, 69, 71, 73, 74 | near clk_sys 64.512 MHz and its products; the lower edge of the 75 MHz IF LPF region. Not a clean comb. |

**Our FPGA clocks do not land on these points:**
- 64.512 × k: 64.5, 129.0, 193.5 MHz, ...
- 12.288 × k: 61.44, 73.73, ..., 430.08 MHz. That is 80 kHz off 430 MHz, outside the 3 kHz
  passband.
- 3.072 × k: 144.384, 430.08, 433.152 MHz (not on the grid).
- 1.194667 × k: 59.73, 71.68 MHz (both 270+ kHz off).

So the VHF/UHF birdies most likely come from the main CPU / USB clocks, not from the FPGA. To
confirm, repeat 110, 150, 190, 430 and 432.000 MHz:
1. with ICOM's firmware (its CPU clocks);
2. with our firmware and the LCD / backlight / SD activity stopped.

**About "the FPGA NCO sits at 25.162 MHz on integer MHz".**
- On integer MHz the signal reaches the ADC at the IF window edge, 39.35 MHz (aliased to
  25.162 MHz). At the other end of the 1 MHz LO step it is at 38.35 MHz.
- The IF filter cut-off frequencies are exactly these edges (SM p.76: LPF fc = 39.35 MHz,
  HPF fc = 38.35 MHz, BPF 38.85 MHz). Every integer MHz is therefore received at the filter edge,
  where a few dB are lost.
- That is a small, uniform loss. It is not the 15..50 dB holes above.

## 3. Mitigations

1. **DC-DC sync frequencies (FPGA default, no hardware change):**
   - The present DCCLK1 = clk / 54 = 1.194667 MHz puts harmonics into 80 / 40 / 20 / 10 m: 3.584,
     **7.168**, 14.336 and 28.672 MHz.
   - Better choices inside the converters' windows (TPS62110 0.8-1.4 MHz, ADP2370 0.8-1.6 MHz):
     - **N1 = 56: 1.152 MHz**, whose only harmonic in an HF band is 28.800 MHz;
     - N1 = 60: 1.0752 MHz, only 29.030 MHz.
   - DCCLK2 = clk / 21 = 3.072 MHz has no harmonic in any band below 30 MHz (6.144 and 9.216 lie
     between bands). Keep it. Its VHF/UHF harmonics are 144.384 and 433.152 MHz.
   - Proposed default: `A7 55 38 15` (N1 = 0x38 = 56, N2 = 21). This is a one-define change of
     `P_DC_DEFAULT` once the radio has checked SINAD and the code-8 picture with that A7 word at
     run time.
2. **Spread the DC-DC lines** (optional FPGA feature): dither N1 / N2 inside their windows every
   few periods. That turns the lines into low-level noise. Wait for the A7 discrimination test
   first.
3. **VHF/UHF clock combs (CPU side):**
   - Above 25 MHz the LO can be chosen one step higher or lower, with the FPGA word compensating.
     That moves the IF, but **not** an RF-domain birdie: a line radiated into the front end stays
     at the RF frequency. It only helps against spurs generated inside the IF / ADC chain.
     Whether that applies is decided by repeating 432.000 MHz with the other LO choice (FPGA word
     25.162 + 1 MHz → IF 38.35 MHz):
     - the line stays → RF-domain (CPU 48 MHz comb): fix at the source (clock spreading, LCD
       clock choice, shielding);
     - the line moves or vanishes → an IF-chain spur: add the frequency to a sub-CPU table that
       picks the other LO.
   - **IF placement:** with 0.5 MHz LO steps (if the LMX2571 programming allows it; sub-CPU work)
     the IF would always lie in 38.6..39.1 MHz, inside the filter. That removes the edge loss on
     integer MHz.

## 4. OWN18: DCCLK1 = clk / 56 = 1.152 MHz (2026-12-09)

**Data sheets** (quoted in fpga/DATASHEET_CHECK.md items 9 and 10):
- TPS62110 (IC1, on DCCLK1_N): "synchronize the converter to an external clock within a frequency
  range from 0.8 MHz to 1.4 MHz only" (p.12); sync duty 30..90 %, VIH 1.5 V (p.7).
- ADP2370 Rev. E (IC2 / IC3, on DCCLK1_P; FSEL tied to VIN on the board, SM p80):
  - Table 1: "Frequency Synchronization Range, FSEL = VIN: 0.8 .. 1.6 MHz";
  - "Typical Sync Duty Cycle Range ... 3.2 V <= VIN <= 5 V: 20 .. 55 %; 5 V <= VIN <= 15 V: 20 .. 70 %";
  - threshold high 1.2 V.
- 1.152 MHz with P = 28 / 56 = 50.0 % (and N = 50 %) lies inside all of these (also inside
  `P_DC1_NMIN`..`NMAX` = 49..76).

**Harmonics of 1.152 MHz:**

| Bands | Harmonics in band |
|---|---|
| 630 / 160 / 80 / 60 / 40 / 30 / 20 / 17 / 15 / 12 m and CB | none |
| 10 m | 28.800 MHz |
| 6 m | 50.688, 51.840 MHz |
| 4 m | 70.272 MHz |
| airband 108-137 MHz | every 1.152 MHz, as with any ~1 MHz clock |
| 2 m and 70 cm | several (any ~1 MHz clock has them; the order is 125+ and 373+) |

The old divider (clk / 54 = 1.194667 MHz) put lines into 80 / 40 / 20 / 10 m at 3.584, 7.168,
14.336 and 28.672 MHz.

**Divider ranking** (number of in-band HF hits including CB):
- N1 = 56: 1 (28.8);
- N1 = 60: 1 (29.03);
- N1 = 49, 53, 58, 65: 2 each.

**Builds and diag:**
- OWN18 `out/fpga/ic705_fpga_047e888d.rbf` (370 173 B) and OWN18T `out/fpga/ic705_fpga_T_618af177.rbf`
  (386 152 B), VERSION 0x46441108, reset default `A7 55 38 15`.
- Diag: add `0xA7553815u` to `mb_dcdc_ok()` (m_boot_glue.h).
- `mb_dcdc_restore()` sends `a7000000` (static low = the power-save mode with the 478 Hz sidebands)
  when `ifdsp off`. With sync as the FPGA default since OWN9, it should send the default `a7553815`
  instead.
