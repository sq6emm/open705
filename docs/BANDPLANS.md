# Band plans of the out-of-band transmit warning (IARU R1 / R2 / R3)

Added 2026-12-22 (fw 20261222v93). MENU > Receiver > **Band plan** chooses which table of amateur bands the transmit warning uses:
**IARU R1 (Europe, Africa, default)**, **IARU R2 (Americas)**, **IARU R3 (Asia, Pacific)**. Stored key `region` = `1` | `2` | `3`
(short code `Zg`; `1` is the default and is left out of the stored text; a missing key = `1`; any other value is refused with ERANGE).

What the setting changes, and what it does not:

| Changes (warning only) | Does NOT change |
|---|---|
| the colour of the main frequency (amber outside the region's bands) | the airband lock 108-137 MHz (MENU > Receiver > Airband TX) |
| the TX key-up warning: "TX outside the IARU R2 amateur bands" (screen), "outside the IARU R2 amateur bands" (log, `tx status`, console) | PMR446 lock (MENU > Receiver > PMR446 TX) |
| EV_TX_STATE flag `O705_TXF_OUTBAND` (API), the CI-V / API view of it, `tx class <Hz>` | no transmit filter 200-390 MHz and the IF notch 37-49.999 MHz (no TX) |
| `o705_tx_freq_class_r(hz, air, region)` in `api/o705api.h` (`o705_tx_freq_class` = region 1) | the 60-69.99 MHz power cap, the tuning range 30 kHz-199.999 / 400-470 MHz |

The warning is a warning only: nothing is blocked because of the band plan (owner decision 2026-12-14, "TX unlocked everywhere").
All messages on the radio are English (owner rule 2026-12-22); v19 .. v92 said "OUTSIDE the standard bands" plus a Polish suffix.

## Sources and how reliable this table is

* ITU Radio Regulations, Article 5, table of frequency allocations (2020 edition, Vol. 1), amateur and amateur-satellite rows, with the
  footnotes named below: 5.67A (135.7-137.8 kHz), 5.80A (472-479 kHz), 5.133B (5351.5-5366.5 kHz), and the per-region rows from 1.8 MHz up.
* IARU Region 1 band plans (HF band plan, VHF/UHF/microwave Managers Handbook), IARU Region 2 band plan, IARU Region 3 band plan.
* **Honest note:** these were written from the documents as known to the author on 2026-12-22, **not re-checked against the current PDFs
  during this change (no network access in the build environment)**. The edges are the ones in widespread use and agree with the existing
  R1 table where the two overlap; footnote numbers and every national exception should be spot-checked against the current RR / IARU
  texts before a release states them as authoritative. Rows marked (n) are national, not ITU-wide.
* The table lists the band's **usable amateur allocation** as a warning boundary, primary or secondary alike. It is not a licence: the
  operator's own licence class, power, mode and sub-band limits always apply (the radio does not check them).

## The three tables (every edge, MHz; code: `o705_hamb` R1, `o705_hamb_r2`, `o705_hamb_r3` in `main/firmware/api/o705api.h`)

| Band | R1 (as before, unchanged) | R2 | R3 | ITU / note |
|---|---|---|---|---|
| 630 m | 0.472-0.479 | 0.472-0.479 | 0.472-0.479 | RR 5.80A, secondary, all regions; not applicable in some countries (5.80B); power limits national |
| 160 m | 1.810-2.000 | 1.800-2.000 | 1.800-2.000 | R1: amateur primary 1.810-1.850, the rest nationally (IARU R1 plan 1.810-2.000); R2 / R3: 1.800-2.000 ITU (shared); (n) many countries use less |
| 80 m | 3.500-3.800 | 3.500-4.000 | 3.500-3.900 | R1 3.500-3.800 (IARU R1 plan; 3.800-4.000 is not amateur in most of R1); R2 3.500-4.000; R3 3.500-3.900 |
| 60 m | 5.3515-5.3665 | 5.3515-5.3665 | 5.3515-5.3665 | RR 5.133B (WRC-15), secondary, all regions. (n) the USA uses 5 channels (5.3320, 5.3480, 5.3585, 5.3730, 5.4050 MHz centre) outside this window - they are flagged as outside; the UK and others have their own segments |
| 40 m | 7.000-7.200 | 7.000-7.300 | 7.000-7.200 | 7.000-7.200 all regions, 7.200-7.300 amateur in R2 only (broadcasting in R1 / R3) |
| 30 m | 10.100-10.150 | 10.100-10.150 | 10.100-10.150 | all regions, secondary |
| 20 m | 14.000-14.350 | 14.000-14.350 | 14.000-14.350 | all regions |
| 17 m | 18.068-18.168 | 18.068-18.168 | 18.068-18.168 | all regions |
| 15 m | 21.000-21.450 | 21.000-21.450 | 21.000-21.450 | all regions |
| 12 m | 24.890-24.990 | 24.890-24.990 | 24.890-24.990 | all regions |
| 10 m | 28.000-29.700 | 28.000-29.700 | 28.000-29.700 | all regions |
| 6 m | 50.000-52.000 | 50.000-54.000 | 50.000-54.000 | R2 and R3: 50-54 MHz amateur primary (some R3 countries less, RR 5.166-5.168). R1: no general ITU allocation; nationally 50.0-52.0 in Poland and many others, 50-54 in a few, 50.08-50.28 in others (n) |
| 4 m (70 MHz) | 70.000-70.300 | - | - | no ITU amateur allocation in R2 / R3 and none Region-wide in R1: only some R1 countries, nationally (Poland 70.0-70.3 as in the table; UK / Ireland 70.0-70.5 and others differ) (n). In R2 / R3 70 MHz is always outside |
| 2 m | 144.000-146.000 | 144.000-148.000 | 144.000-148.000 | R1: 144-146 primary (146-148 only nationally, (n) e.g. a few countries); R2 / R3: 144-148 primary |
| 70 cm | 430.000-440.000 | 420.000-450.000 | 430.000-440.000 | R1: 430-440 (IARU R1 plan; part of the band is shared with other services nationally). R2: 420-450 amateur (secondary to radiolocation; (n) USA 420-450 with limits, Canada 430-450, Brazil other). R3: IARU R3 plan 430-440; (n) Australia 420-450 and other countries wider, Japan 430-440 |

Amateur-satellite allocations (7.0-7.1, 14.0-14.25, 18.068-18.168, 21.0-21.45, 24.89-24.99, 28.0-29.7, 144-146, 435-438 MHz) lie inside
the rows above. Outside the radio's transmit ranges and therefore in no table: 1.25 m (R2 222-225 MHz, inside the 200-390 MHz no-TX gap) and 33 cm
and above (above 470 MHz). 2200 m (135.7-137.8 kHz) is receivable but in no table (see below).

## How the existing R1 table treats the national cases (kept exactly as it was)

| Case | R1 table |
|---|---|
| 60 m channels (UK, USA ...) | one window 5351.5-5366.5 kHz, other 5 MHz allocations are "outside" (warning) |
| 4 m | 70.000-70.300 MHz (Poland); 70.300-70.500 is "outside" even where it is allowed (UK, Ireland ...) |
| 6 m | 50.000-52.000 MHz; 52-54 MHz is "outside" even where allowed |
| 2 m above 146 MHz | "outside" (a few R1 countries allow 146-148) |

Findings on the R1 table while compiling the others (reported, NOT changed): no error found in an edge. Gaps, all deliberate or
national: 2200 m (135.7-137.8 kHz, RR 5.67A, secondary, every region) is not in the table, so it counts as outside and also carries the
"no LPF" note (below 1.8 MHz); 6 m is narrower than the ITU R2 / R3 allocation by design (R1 national).
**Owner decision 2026-12-22:** the R1 table stays as it is (4 m 70.0-70.3, 6 m 50-52, 60 m 5351.5-5366.5 kHz) and 2200 m stays out
(transmit there is not allowed anyway). National allocations may be wider than any table here (for example 6 m up to 54 MHz or 4 m up to
70.5 MHz in some R1 countries): the radio then warns although the licence allows it; it is a warning only. The README carries the same
table; the test fw-state `readme_bandplans` compares it with `o705api.h`.

## Where the code is

* Tables and class rule: `main/firmware/api/o705api.h` (`o705_hamb`, `o705_hamb_r2`, `o705_hamb_r3`, `o705_hamtab`, `o705_ham_of_r`, `o705_tx_freq_class_r`).
* RT-core: `main/firmware/rtcore/tx.c` (`tx_reg`, key `region` with the SEND-jack keys: `tx_send_check` / `tx_send_load` / `tx_setting`), stored form in `rtcore/eepcfg_keys.h` (`Zg`, default `1` omitted).
* Application: `app/radio.c` (`rad_tx_reg`, `rad_tx_class`, `rad_tx_warn_text`), `app/menu.c` (row "Band plan", sent like the other RT-core keys).
* Tests: `emu/fw/test_fw_tx.py` (`region`, `region_keyed`, `app_region`, `region_menu`), `test_fw_settings.py` (`region_key`, `region_old_text`), `test_fw_ui.py` (`freq_region`).
* An API client that changes `region` through SETTINGS_PUT changes the RT-core's warning flags at once; the application's own colour copy
  (`rad_tx_reg`) follows when the setting is made in the MENU or after the next start (same as `txair`).
