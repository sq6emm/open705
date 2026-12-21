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

## Method (20261220: the reproducible pipeline, tools/smeter_fit.py)

Data: HP 8642B sweeps with the bench script (tools/bench/smcal.py), one log line per point:
`<f> USB <conf> ant <dBm> dBm (HP <set>): fw <dBm> dBm raw <raw> [PRE n ATT n]`, conf = off | pre | pre2 | att, plus
`<f> USB <conf> ant off: ... raw <raw> (floor)` (the noise floor). 2026-12-20: out/smcal_v66_off.txt (PRE off, 33 frequencies) and
out/smcal_v69_preatt.txt (P.AMP1 / P.AMP2 / ATT, 33 frequencies) and out/smcal_prelf.txt (off / P.AMP1 / P.AMP2 at 30, 40, ..., 300 kHz;
fit out/smcal_prelf_fit.txt); copies for the test in emu/fw/fixtures/smcal/ (gzip). The table has 61 rows (rtcore/rx.c SM_ROWS_MAX and
app/menu.c MENU_CAL_ROWS = 64).

1. **Fit** (`python3 tools/smeter_fit.py fit <logs>`, in the tools container): per frequency and configuration the points with raw
   30..480; a straight line raw = slope x dBm + b; the top point dropped while it lies more than 1 dB below the line (compression),
   the bottom point while it lies more than 1 dB above it (the noise floor lifts it - more with P.AMP); OFF = the mean of
   dBm - raw / 5.175 over the kept points (the firmware's fixed slope; the fitted slopes are 5.13..5.20 /dB).
2. **Deltas**: PRE = OFF(off) - OFF(pre), PRE2 = OFF(off) - OFF(pre2), ATT = OFF(att) - OFF(off). They need no absolute level, so they
   are valid wherever the generator path is in doubt.
3. **Rows** (`... table <logs> [--write]`): the RF front end's own row edges (rtcore/rfpath.c rows[].lo: BPF / LPF / path changes,
   + 470 MHz; the 200..400 MHz receive gap gets no row); a front-end row with several measured frequencies is split at the geometric
   mean of neighbours (row 0, 30 kHz..1.6 MHz, has the LF roll-off); a row takes its measured frequency's values (src MEAS), else
   log-f interpolation between the nearest measured rows of the same path class - HF < 60, 4 m 60..74.8, 74.8..108, 108..137,
   137..470 MHz (src INTERP); ATT = 0 from 74.8 MHz (no attenuator on V/UHF); neighbours equal in every column are merged.
   **OFF of rows whose measured frequencies are >= 150 MHz keeps the 2026-12-09 direct calibration (src C1209)**: in the
   2026-12-20 session the HP -> pad path read UHF low (432 MHz 17 dB below the 12-09 direct value, the same on every firmware / sub
   version); `--uhf-new` takes the new values once a direct UHF sweep exists. PRE / PRE2 there are this session's (deltas).
   The table goes into rtcore/rx.c (the RT-core's dBm) and app/meter.c (the MENU's view, "P1 / P2 / ATT") between the
   SMCAL-BEGIN / SMCAL-END markers; struct { hi, off, pre, pre2, att (dB x 10), src }; P.AMP2 uses its own column.
4. **Check** (`... check <logs>`): every point of each linear region through the table as the firmware computes (integer
   raw x 10000 / 5175 + OFF - PRE(level) + ATT): max error per row, its worst frequency / configuration, and the "shape" error (the
   level offset taken out). fw-rx smeter_rows does the same through the FIRMWARE's rx_smeter_dbm10 on the emulator and checks that
   both tables are exactly what the generator makes from the fixtures. Target <= 1 dB on MEAS rows (2026-12-20 with the LF sweep:
   max 1.0 dB, 144 MHz P.AMP1). P.AMP points below O705_PRE_MIN_HZ are fitted (their columns are in the table) but not checked: the
   firmware never reads with P.AMP there (the lockout below).

To recalibrate: put the new logs into emu/fw/fixtures/smcal/ (gzip), `tools/smeter_fit.py table <fixtures> --write`, build, fw-rx.

## P.AMP lockout below 100 kHz (20261220, owner: "PRE must not be usable at the lowest frequencies")

The LF sweep (out/smcal_prelf_fit.txt, HP 8642B, USB) shows both pre-amplifiers LOSING signal at the bottom of the range; OFF itself
rolls off steeply too (OFF -90.6 dBm @30 kHz, -98.9 @50k, -103.8 @70k, -107.4 @100k, -110.1 @150k, about -111.5 from 200 kHz):

| f kHz | 40 | 50 | 60 | 70 | 80 | 90 | 100 | 110 | 130 | 150 | 200 | 300 |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| P.AMP1 gain dB | -11.7 | -8.5 | -5.1 | -3.3 | -2.0 | +0.5 | +1.9 | +3.9 | +6.1 | +7.4 | +8.2 | +10.3 |
| P.AMP2 gain dB | -10.3 | -7.6 | -4.1 | -2.0 | -0.4 | +2.8 | +4.5 | +6.5 | +8.8 | +10.1 | +11.3 | +13.5 |

One constant, `O705_PRE_MIN_HZ` = 100000 (main/firmware/api/o705api.h; tools/smeter_fit.py `PRE_MIN_HZ` must equal it - fw-rx
smeter_rows checks), on the DIAL frequency (what the display shows):

- the RT-core refuses SET_PREAMP 1 / 2 below it with O705_EDENIED (0 is always taken) - so the API and CI-V `16 02 01` / `16 02 02`
  (answer FA) cannot switch it on;
- an active P.AMP1 / P.AMP2 goes off when the dial goes below it (SET_FREQ, also stored while the receiver is stopped, RX_START, the
  RIT / split retune): W.pre = 0, EV_STATE without PRE1 / PRE2, the RF frame without HPREONS (sent again even inside the same RF row).
  It does **not** come back by itself above 100 kHz;
- the application's P.AMP key / FUNCTION tile / MENU item below it shows "P.AMP off below 100 kHz" and sends nothing; at start-up a
  remembered P.AMP is not sent below it.

Tests: fw-rx pre_lockout (API), fw-civ pre_lockout (CI-V), fw-input pamp_lockout (the key and the message).

## V/UHF rows from the tone-in-passband sweep (20261220v81)

The V/UHF "loss" of the 2026-12-20 sweeps (UHF read up to 17 dB low against 12-09) was a measurement artefact. The TCXO ran -4.2 ppm
(REFV was never driven before v78), which put the +1 kHz test tone at the USB filter edge at 400+ MHz. The new sweep places the tone
inside the passband: out/smcal_v72_vuhf_tone.txt (off / P.AMP1 / P.AMP2 at 155, 174, 199, 400, 432.174, 440 and 469 MHz; fit
out/smcal_v72_vuhf_tone_fit.txt: OFF -122.06 / -120.04 / -111.03 / -119.40 / -118.00 / -117.43 / -105.57 dBm, PRE about +11..16 dB,
PRE2 = PRE1 on V/UHF). The fixture is emu/fw/fixtures/smcal/smcal_v72_vuhf_tone.txt.gz.

tools/smeter_fit.py: a log whose name contains `vuhf` is the only source of points >= 150 MHz. The >= 150 MHz points of the other
logs are dropped, and those rows take its OFF (src MEAS, as `--uhf-new`); OFF_1209 is no longer used when such a log is given. The fit
also applies the floor rule against the fixed-slope line (a bottom point more than 1 dB below it is dropped; 400 MHz P.AMP raw 41 / 57).
Replay: every measured row within 1 dB.

**Sweeps until the TCXO trim is confirmed on every radio:** place the tone at f + 1500 Hz - ppm x f, so that it sits in the middle of
the USB passband whatever the reference error (tools/bench/smcal.py SMTONE / SMPPM).
