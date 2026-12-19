# S-meter calibration (IARU R1) - measured 2026-12-09

Owner decision: IARU Region 1 - S9 = -73 dBm below 30 MHz, S9 = -93 dBm from 30 MHz up, 6 dB per S-unit
(S1 = -121 / -141 dBm), above S9 in dB. Display "S9+20" etc.; optional dBm readout.

Source: HP 8642B straight into the antenna socket (no pad). HP level checked on the Siglent SVA1032X
(out/radio2/hp8642_direct_full.txt): HP gives -1.95 dB at 70 kHz, -1.65 dB 100 kHz..3.6 MHz, -0.2 dB 5..150 MHz,
-0.45 dB at 432 MHz; set levels were corrected. Chain: diag 0.8 (08E) + FPGA OWN14 + IF-DSP 21B, USB FIL2, AGC M.
Raw = the S-meter word as printed by `radio status` (raw N). Data: out/radio2/smeter_curve_hp.txt (3 dB steps
-139..-13 dBm, 14 frequencies), fits out/radio2/smeter_fit_common.txt, PRE/ATT out/radio2/smeter_pre_att_hp.txt.

## Model
The detector is logarithmic: **dBm = raw / 5.175 + OFF(f) - PRE(f) + ATT(f)** (ATT term is +20 dB when ATT on),
linear within 0.2-0.4 dB (144 MHz: 0.96 dB near the top, compression above -20 dBm) over raw ~30..500,
i.e. about -110..-16 dBm on HF. Below raw ~30 the reading is the receiver noise floor: show it as is (S1-S3), do not
extrapolate. raw 0 = below floor.

| f (measured) | use for | OFF dBm (PRE off) | PRE dB | ATT dB | fit max err |
|---|---|---|---|---|---|
| 70 kHz | < 100 kHz | -103.82 | -2.7 | -19.1 | 0.27 |
| 137.5 kHz | 100 k - 300 k | -110.45 | +6.6 | -19.7 | 0.28 |
| 475 kHz | 300 k - 1 M | -112.10 | +10.8 | -19.7 | 0.40 |
| 1.84 MHz | 1 - 2.5 M | -112.40 | +10.8 | -19.7 | 0.36 |
| 3.6 MHz | 2.5 - 5 M | -112.25 | +10.8 | -20.1 | 0.42 |
| 7.074 MHz | 5 - 8.5 M | -111.02 | +11.2 | -20.1 | 0.21 |
| 10.136 MHz | 8.5 - 12 M | -112.09 | +10.6 | -19.7 | 0.67 |
| 14.074 MHz | 12 - 17 M | -111.36 | +10.4 | -19.9 | 0.28 |
| 21.074 MHz | 17 - 24 M | -110.84 | +10.8 | -20.3 | 0.14 |
| 28.074 MHz | 24 - 30 M | -109.03 | +12.2 | -20.1 | 0.34 |
| 50.313 MHz | 30 - 60 M | -109.66 | +11.8 | -20.1 | 0.30 |
| 70.154 MHz | 60 - 100 M | -101.52 | +10.4 | -19.5 | 0.21 |
| 144.174 MHz | 100 - 300 M | -123.90 | +13.1 | none | 0.96 |
| 432.174 MHz | >= 300 M | -119.06 | +15.5 | none | 0.22 |

Notes: 18/24.9 MHz not measured (use the neighbouring rows; verify later). 70 kHz and 70 MHz are 8-10 dB less
sensitive (front-end roll-off / 4 m path); PRE hurts at 70 kHz. Raw slope is the same on every band (5.15-5.19/dB).
Accuracy limit: Siglent level accuracy (~0.5 dB) + fit error.

## IF centring (20261219v13, sub-CPU firmware 2.12): what it does to these rows

From 25 MHz up the rows above were measured with ICOM's first-LO plan (LO in 1 MHz steps), i.e. with the IF of the
measurement frequency off the middle of the 38.35..39.35 MHz IF window (SM p.76: HPF fc 38.35, BPF 38.85, LPF fc 39.35 MHz).
With the centred plan (`sub/subfw/ifplan.h`) the same frequencies sit near the middle:

| row (measured at) | IF then (ICOM plan) | IF now (centred plan) | moved |
|---|---|---|---|
| 28.074 MHz | 39.276 MHz (74 kHz from the LPF edge) | 38.926 MHz | -350 kHz |
| 50.313 MHz | 39.037 MHz | 38.837 MHz | -200 kHz |
| 70.154 MHz | 39.196 MHz | 38.896 MHz | -300 kHz |
| 144.174 MHz | 39.176 MHz | 38.876 MHz | -300 kHz |
| 432.174 MHz | 39.176 MHz | 38.876 MHz | -300 kHz |

**Measured difference: none yet.** The filter shape inside the window is not in the service manual and has not been
measured; docs/VHF_SINAD.md estimates up to 3 dB loss AT the edges and less inside. All five rows were taken 74..313 kHz
inside the upper edge, so the reading at these frequencies can only rise (expected 0..1 dB; at 28.074 MHz, the one closest
to the edge, perhaps more). Before, a station on a whole MHz (IF on the edge) read up to ~3 dB low with the SAME row; now
every frequency reads at the middle-of-window gain, so the per-band rows apply more uniformly than before.

The OFF values are left unchanged until the radio run (radio test plan, docs/STATUS.md 20261219v13): HP 8642B at the five
row frequencies and on the whole MHz next to them (144.000, 432.000 ...), -73 / -93 dBm, `radio status` raw with the
centred plan vs the v07 readings (ICOM plan); at x.500 MHz both plans put the IF at 38.85 MHz, so there the two must agree. A difference above 0.5 dB goes into the row's OFF.
The emulator's receiver model (emu/diag/test_m_ifdsp.RxModel) has a flat IF: it shows no difference by construction.
