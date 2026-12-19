# SINAD above 30 MHz: what limits it in our chain, and what to measure (2026-12-09, desk analysis)

## Starting point

OWN17 + our IF-DSP, 10 dB-SINAD set-up as in the sensitivity runs, carrier at −50 dBm, USB FIL2:

| Frequency | HP 8642B | Siglent (this morning) | OWN15 + ICOM priming, same HP |
|---|---|---|---|
| 50 MHz | 57 dB | — | — |
| 144 MHz | 51 dB | ~62 dB | 51 dB |
| 432 MHz | 40 dB | ~58 dB | 40 dB |

The HP and the Siglent disagree by 11 / 18 dB on the same radio and chain. So at −50 dBm, either the
source or the source-radio combination (reciprocal mixing of one source's phase noise) sets these
numbers, not the FPGA. Same-HP results with ICOM priming and with our own set-up are identical.

## The chain above 25 MHz (SM p.76) and where each part could limit SINAD

RF → band BPF → mixer IC352 with the first LO (LMX2571, sub-CPU) → IF about 38.85 MHz: LPF
fc = 39.35 MHz, BPF, HPF fc = 38.35 MHz → ADC at 64.512 MS/s (second Nyquist zone: the IF appears
at 64.512 − IF = 25.16..26.16 MHz) → our DDC (NCO = 25.162 MHz + f mod 1 MHz) → DFR_RXIF → DSP.

| Candidate | Size of the effect | Verdict |
|---|---|---|
| **NCO** (32-bit phase, 18-bit cos/sin table with Taylor correction, `nco.v`) | phase resolution 0.015 Hz; spurs below −110 dBc (simulated image rejection 115 dB, `test_top`); identical on HF, where we reach 60-67 dB | not the limit |
| **DDC filters** (CIC5/168 + 256-tap FIR /8) | alias rejection > 100 dB for the 2.4 kHz audio band; the same filters give 60-67 dB on HF | not the limit |
| **Output word** (24 bit; ×2 ×0.562) | quantisation floor at about −140 dBFS | not the limit |
| **IF position on the filter edge** | with 1 MHz LO steps, f mod 1 MHz = 0 puts the IF at 39.35 MHz (LPF fc) and f mod 1 MHz → 1 MHz puts it at 38.35 MHz (HPF fc): up to 3 dB less signal at the edges. Noise after the filter drops too, so SINAD loses about 0..3 dB at a high level and more only near the sensitivity limit | small; measurable (M2) |
| **ADC sample-clock phase noise** | the IF is undersampled: clock phase noise transfers to the signal scaled by 20 log(IF / fs) = −4.4 dB at 38.85 MHz (on HF at 7 MHz: −19 dB). So the TCXO / IC416 clock path weighs about 15 dB more at VHF than on HF | possible contributor; same hardware as ICOM |
| **First LO (LMX2571)** | the sub firmware writes ICOM's register set (sub/PARITY.md: start table, LO registers, "done (compared)"); loop filter and VCO are hardware. Fractional-N spurs and near-in phase noise grow with N: +9.5 dB from 144 to 432 MHz (20 log 3) | the most likely limit at 432 MHz, identical to stock |
| **Clock combs** (docs/BIRDIES.md: CPU 10 / 12 / 48 MHz families, DC-DC) | only on specific frequencies | exclude by choosing test frequencies off the combs |
| **DC-DC sync** | with sync on: 3.072 MHz, and from OWN18 1.152 MHz | power-save sidebands are gone (31.8 → 57.5 dB on HF) |

## Measurements to run (clean source, our chain; ICOM's chain only for reference, no ICOM code in the radio)

- **M1. Level sweep at 144.300 and 432.300 MHz:** −110 … −40 dBm in 10 dB steps, SINAD per step.
  - SINAD that rises 1:1 with level and then flattens → the flat part is the source or LO phase
    noise, or reciprocal mixing.
  - The flat value should equal the same test on HF if the LO is not the cause.
- **M2. Position inside the 1 MHz LO step:** 144.000 / .100 / .500 / .900 MHz and the same at 432,
  −90 dBm and −50 dBm. A dip at .000 and .900 is the IF filter edge.
- **M3. Audio spectrum** (2 s, 0.5 Hz bins, as in the 478 Hz hunt) at 144.300 and 432.300 MHz,
  −50 dBm:
  - discrete sidebands → spurs (note their offsets: PLL reference or fractional spurs, clock combs);
  - a smooth skirt rising towards the carrier → phase noise. Compare the skirt at 144 and 432: a
    +9.5 dB rise points to the LO.
- **M4. Two sources at the same setting:** HP 8642B and Siglent at 144.3 / 432.3 MHz, −50 dBm. A
  difference of more than 1 dB is the source, not the radio. Record which one is used for every
  number from now on.
- **M5. LO check without RF:** antenna terminated, receiver at 432.300 MHz, raw ADC snapshot (words
  64..95) and the audio spectrum. Any line there is internal.
- **M6. Optional, with the HP's low-noise mode:** repeat M1 at 432 MHz to see whether the 40 dB was
  the HP's own phase noise in that range.

## FPGA-side improvements

1. **A long IQ capture for offline phase-noise / spur analysis** (proposal OWN19): 4096 complex DDC
   samples at 48 kS/s (85 ms, 11.7 Hz bins) into M9K, frozen by an A9 read like the raw snapshot,
   read through words 96..127 in chunks. Cost about 200 kbit of the ~390 kbit free, plus little
   logic.
   - It shows the carrier's close-in spectrum as the DSP gets it, before AGC and audio, and
     separates LO / clock noise from anything the DSP or the codec adds.
2. **IF centring** (sub-CPU, not FPGA): LO in 0.5 MHz steps, so the IF always sits in
   38.6..39.1 MHz, away from the 38.35 / 39.35 MHz filter edges. The FPGA only follows the FP word
   (NCO = 64.512 − IF), so no FPGA change is needed. Worth it only if M2 shows the edge dip.
   **Done 20261219v13 (sub-CPU 2.12):** LO in 100 kHz steps, IF 38.85 MHz +- 100 kHz (`sub/subfw/ifplan.h`, docs/STATUS.md).
3. **Birdie avoidance** (sub-CPU table): for the known comb frequencies, pick the other LO step.
   That helps only against IF-chain spurs (docs/BIRDIES.md 3).
4. Nothing in the NCO / DDC is near the measured limits; no change proposed there.
