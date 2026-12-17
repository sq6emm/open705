# Wide band scope (±50 kHz .. ±1 MHz): design and FPGA OWN15

Status 2026-12-09. FPGA part built and simulated (`fpga/sim/test_scope_wide.py`); the IF-DSP part
is a task for the IF-DSP agent (section 5). TX stays banned; nothing here touches the transmitter.

## 1. How the stock IC-705 makes its wide scope

The FFT runs in the **IF-DSP**, not in the FPGA and not on the main CPU. The FPGA only
down-converts and decimates.

- **FPGA:** a second DDC, separate from the receiver DDC, centred on the scope centre (the FP-link
  frequency plus the offset of opcode 0x12). It decimates to fs = 3.072 MHz / D, with
  D = trunc(1536 / span_kHz) taken from CPU opcode 0x31 bits 8..0. Span 1000 kHz (±500 kHz)
  gives D = 1, fs = 3.072 MS/s. Sources: `fpga/SPEC.md` 4.2a and `ifdsp/docs/ref/sharc_core.md`
  6.2, both [C] from ICOM's DSP program 3.06.
- **FPGA to DSP link:** two complex 24-bit samples per 48 kHz frame (96 kS/s of link capacity).
  - Pair 0: DFR_SCIF L and R (SPORT3 A).
  - Pair 1: DFR_WFM R (SPORT4 B), with the low bytes of the three words carrying y1.
  - (0x7FFFFF, 0x7FFFFF) = trigger, (0x800000, 0x800000) = filler.
  - For wide spans the FPGA captures a **burst of 2048 contiguous samples** at fs, then sends it
    at the link rate (1024 frames = 21.3 ms) and a trigger. The DSP takes the 2048 samples before
    the trigger and does a 2048-point FFT, once every 1/30 s.
- **Pins** (checked in the service manual with `tools/smview.sh`):
  - p.83: DFR_SCIF on ball G2 through R535; DFR_RXIF on D1 through R534.
  - p.81: DFR_SCIF reaches IC202 DAI_P07 (M8); DFR_WFM reaches DAI_P06 (M11); BCLK reaches
    DAI_P04 (L14); FRM reaches DAI_P14 (N14).
- **FPGA to CPU:** there is **no data path**. The CPU gets the FFT result from the DSP as replies
  on SPIB (HSK0 handshake). The only FPGA output the CPU can read is FRM (P2_9), and only for the
  A9 debug read-out.
- **Capacity:** each DAI line carries 64 bit per frame, i.e. 3.072 Mbit/s. This is why the FFT
  has to sit behind the link: in the DSP, as ICOM does it.

## 2. What reaches the ADC: is ±1 MHz physically there?

Block diagram, SM p.76:

- **0.03 .. 25 MHz (direct sampling, HIFS/DIRECTS path):** the RF goes through the RX-BPF bank
  (B1 0.03-1.6, B2 1.6-2.0, B3 2.0-3.4, 3.4-6.9, 6.9-13.9, 13.9-20.9, 20.9-40 MHz) and an LPF with
  fc = 25 MHz, then straight to the ADC at 64.512 MS/s.
  - ±1 MHz and more is physically present, limited only by the BPF band edges. On 160 m the
    1.6-2.0 MHz filter is narrower than 2 MHz, so its edges show.
- **25 .. 470 MHz (superhet):**
  - Mixer IC352, then the IF chain: IF AMP Q341, LPF fc = 39.35 MHz, BPF 38.85 MHz, then IC301
    with an HPF fc = 38.35 MHz in the TX direction.
  - The IF window is therefore about **38.35 .. 39.35 MHz, 1 MHz wide** (cut-off frequencies
    from p.76; roll-off not given).
  - With the LO in 1 MHz steps and the FPGA doing the sub-MHz part, the wanted signal sits
    anywhere within ±0.5 MHz of the IF centre. A dial-centred span of ±500 kHz is therefore
    partly outside the IF filter, and ±1 MHz is not available.
  - **Recommendation:** above 25 MHz offer spans up to 500 kHz (±250 kHz). Or show the fixed
    1 MHz IF window with the dial marker off-centre: that needs the scope centre at the IF
    centre, the CPU's offset 0x12.

## 3. Design choice: where the FFT runs

| Option | Cost | Verdict |
|---|---|---|
| FFT in the FPGA (10CL025, 2048-point streaming radix-2^2, 18 bit) | about 4-5 k LE, 15-20 M9K, 24-40 9-bit multipliers. OWN15 uses 20.7 k of 24.6 k LE (84 %), so 3.9 k are free, which is too tight. The 240-bin result still has to cross the same 64-bit-per-frame link. | no |
| **FFT in the SHARC (as ICOM)** | 2048-point complex FFT is about 5 N log2 N = 113 k flops, about 60 k cycles with SIMD. At 30 frames/s that is 1.8 Mcycles/s, **0.7 % of 245.76 MHz**. With window, magnitude, log, 240-bin decimation and droop equalisation it is under **2 %**. The ADSP-21478's FFT accelerator could take even that. | **yes** |
| FFT on the main CPU | no FPGA-to-CPU data path; the samples would have to go FPGA → DSP → SPIB → CPU (about 100 kB/s). | no |

**Power.** The scope DDC (NCO, mixer, CIC5/21, CIC10) already runs in every build. OWN15 adds one
CIC5/10 pair (+1.2 k LE against OWN14, at 64.5 MHz), roughly 5 mW. The DSP's extra FFT is under 2 % of its
core.

## 4. OWN15: what the FPGA does

Span codes in our scope word `6C rr ss aa` (docs/UI_DESIGN.md 4). Codes 0..3 stay with the
IF-DSP's narrow scope on DFR_RXIF. Codes 4..8 are new and use the FPGA scope path:

| ss | Span | D (FPGA) | fs on the link | Bins of a 2048 FFT | Usable |
|---|---|---|---|---|---|
| 4 | 100 kHz (±50) | 15 | 204.8 kS/s | 100 Hz | everywhere |
| 5 | 250 kHz (±125) | 6 | 512 kS/s | 250 Hz | everywhere |
| 6 | 500 kHz (±250) | 3 | 1.024 MS/s | 500 Hz | everywhere |
| 7 | 1000 kHz (±500) | 1 | 3.072 MS/s | 1.5 kHz | HF direct sampling; above 25 MHz only the IF window |
| 8 | 2000 kHz (±1 MHz) | 0 = wide | 6.4512 MS/s (CIC5/10) | 3.15 kHz | HF direct sampling only |

- **Decoding.**
  - `cmd_snoop.v` decodes 6C. For ss 4..8 it sets D and restarts the scope path.
  - rr = 0, or ss outside 4..8, hides the path: filler only, the DSP sees no trigger.
  - ICOM's own words 0x30 / 0x31 keep working. 0x31 with D = 0 also selects the wide mode; ICOM's
    CPU never sends D = 0.
- **Centre:** the FP-link frequency plus the 0x12 offset (signed Hz), as before. For a
  dial-centred scope the CPU sends 0x12 = 0 (or the carrier-point offset).
- **Wide mode** (`scope_ddc.v`, d = 0):
  - A parallel CIC5 /10 (G = 17) runs on the same mixer output; output = y18 << 5.
  - Gain 10^5 / 2^17 = 0.763, i.e. -2.35 dB against the CIC5/21 path.
  - Passband droop at ±1 MHz: -1.7 dB. Alias rejection at the band edge: about 75 dB.
  - |sample| ≤ 2^22, so a sample never equals a control value.
- **Link and framing are unchanged:** burst of 2048 samples, trigger every 1600 frames
  (30 per second). Sending takes 21.3 ms of the 33.3 ms period.
- **Droop:** at D ≥ 2 the CIC10 /D droops near the span edges (ICOM's DSP equalises the outer
  512 bins). The IF-DSP should apply a per-span correction.

## 5. What the IF-DSP agent must change (to be relayed by the coordinator)

1. **Command 6C:** accept span codes 4..8 (today 0..3) and pass them unchanged; the FPGA snoops
   the same word.
2. **Receive the scope link:**
   - SPORT3 A (DFR_SCIF, L/R) and SPORT4 B R (DFR_WFM R) are already clocked by our BCLK/FRM.
   - Per frame, unpack two complex samples:

     | Word | Bits 31..8 | Bits 7..0 |
     |---|---|---|
     | SP3A L | x0 = Q0 | y1[23:16] |
     | SP3A R | y0 = I0 | y1[15:8] |
     | SP4B R | x1 = Q1 | y1[7:0] |

   - Pair (7FFFFF, 7FFFFF) is a trigger, (800000, 800000) is filler.
   - Keep a ring of 2048 or more samples. On a trigger, take the 2048 before it.
3. **Per trigger:**
   - Window (Blackman-Harris), 2048-point complex FFT, |X|^2.
   - Reduce to 240 bins: max or mean of 2048/240 ≈ 8.53 FFT bins per pixel bin, centred so that
     bin 120 = the centre.
   - Log, per-span equalisation, averaging aa.
   - Frame out as today: `Cs qq 3C ff` plus 60 words. s = span code 4..8, fs from the table in
     section 4.
   - The rate rr can decimate the 30 triggers per second to 10 / 20 / 30.
4. **Scaling:** full-scale input gives about 0.97 FS on the link (CIC5/21 path) or 0.76 FS (wide
   path). Calibrate the dB axis against the narrow scope with one tone.
5. **CPU / UI:** only new span values 4..8 (and the rule "8 only below 25 MHz, 7 only below
   25 MHz or as the IF window"). The frame format stays.

## 6. Simulation evidence (`fpga/sim/test_scope_wide.py`, part of `sim/run_all.sh`)

Setup: top-level bench `tb_top`, ADC tone at 7.075 MHz at -12 dBFS, scope centre = FP - 300 kHz
(0x12), so the tone should appear at +301 kHz. 2048-sample bursts in the bench are shortened to
512, keeping the same ratio.

| Word | Expected fs | Peak found | Image rejection |
|---|---|---|---|
| 6C 03 07 00 (span 1000 kHz) | 3.072 MS/s | +300.0 kHz (bin 6 kHz) | 101 dB |
| 6C 03 08 00 (span 2000 kHz) | 6.4512 MS/s | +302.4 kHz (bin 12.6 kHz) | 99.5 dB |
| ICOM 0x31 D = 0 | 6.4512 MS/s | +302.4 kHz | 99.5 dB |
| 6C 03 06 00 (span 500 kHz) | 1.024 MS/s | +302.0 kHz | 100.5 dB |
| 6C 00 08 00 (rate 0) | — | path hidden, 0 data pairs | — |
| 6C 03 02 00 (narrow code) | — | path hidden, 0 data pairs | — |

The stock-protocol scope checks in `test_top.py` (D = 30 burst, levels, trigger spacing) still
pass.

## 7. Build OWN15

`out/fpga/ic705_fpga_3a1d3870.rbf`, CRC-32 3a1d3870, 369 054 B, VERSION 0x46440e08 (based on r13
cdb8f53c + this change). 20 703 / 24 624 LE (84 %), 60 / 132 9-bit multipliers, 214 816 / 608 256
memory bits (35 %), 1 / 4 PLL. Timing met (worst slack +0.223 ns), pin check PASS, suite green
(top 45, scope_wide 10, link 61, ...). Not loaded on the radio.
