# Band plans of the out-of-band transmit warning (IARU R1 / R2 / R3, Japan)

Added 2026-12-22 (fw 20261222v93). MENU > Receiver > **Band plan** chooses the amateur-band table used for transmit warnings and
CI-V transverter profile selection:
**IARU R1 (Europe, Africa, default)**, **IARU R2 (Americas)**, **IARU R3 (Asia, Pacific)**, **Japan** (added 2026-12-22, the default
on a radio installed from the JA packages - section "Japan" below). Stored key `region` = `1` | `2` | `3` | `4` (short code `Zg`; any
other value is refused with ERANGE). A missing key = the default of the radio: `4` (Japan) when the bootloader that started the firmware
is J-keyed, else `1`. v93 .. v98 left `region=1` out of the stored text as a default; since 2026-12-22 every value the operator sets,
`1` included, is stored (`Zg=1`), so an explicit choice survives on a J radio too.

What the setting changes, and what it does not:

| Changes | Does NOT change |
|---|---|
| the colour of the main frequency (amber outside the region's bands) | the airband lock 108-137 MHz (MENU > Receiver > Airband TX) |
| the TX key-up warning: "TX outside the IARU R2 amateur bands" / "TX outside the Japan amateur bands" (screen), "outside the IARU R2 amateur bands" (log, `tx status`, console) | PMR446 lock (MENU > Receiver > PMR446 TX) |
| EV_TX_STATE flag `O705_TXF_OUTBAND` (API), the CI-V / API view of it, `tx class <Hz>` | no transmit filter 200-390 MHz and the IF notch 37-49.999 MHz (no TX) |
| `o705_tx_freq_class_r(hz, air, region)` in `api/o705api.h` (`o705_tx_freq_class` = region 1) | the 60-69.99 MHz power cap, the tuning range 30 kHz-199.999 / 400-470 MHz |
| automatic CI-V transverter selection by RF band (including higher bands listed in [CIV.md](CIV.md)) | transmit authorization or national licence conditions |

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

## Japan (band plan 4, 2026-12-22)

Owner decision 2026-12-22: a fourth band plan "Japan" for the warning, the default on radios installed from the JA packages. In Japan the
1.9 MHz and 3.5 / 3.8 MHz allocations are **segments**: a frequency between two segments is outside (warned), exactly like a frequency
outside a band. The table (`o705_hamb_jp` in `main/firmware/api/o705api.h`, kHz / MHz as stated):

| Band (JA name) | Japan | Note |
|---|---|---|
| 630 m (475 kHz band) | 472-479 kHz | narrow-band all modes, occupied bandwidth <= 200 Hz (CW excepted) |
| 160 m (1.9 MHz band) | 1800-1875 kHz, 1907.5-1912.5 kHz | two segments; 1875-1907.5 kHz and above 1912.5 kHz are outside |
| 80 m (3.5 MHz band) | 3500-3580, 3599-3612, 3662-3687 kHz | three segments (3500-3530 CW; since 2023-09-25 3530-3580 and 3662-3687 narrow-band all modes) |
| 80 m (3.8 MHz band) | 3702-3716, 3745-3770, 3791-3805 kHz | three segments; the table names them "80m" too (the radio has one 80 m band row) |
| 60 m | none | no 5 MHz amateur allocation in Japan; 4630 kHz is an emergency-communication channel only, not a band |
| 40 m | 7000-7200 kHz | |
| 30 m | 10.100-10.150 MHz | |
| 20 m | 14.000-14.350 MHz | |
| 17 m | 18.068-18.168 MHz | |
| 15 m | 21.000-21.450 MHz | |
| 12 m | 24.890-24.990 MHz | |
| 10 m | 28.000-29.700 MHz | |
| 6 m | 50.000-54.000 MHz | |
| 4 m | none | no 70 MHz amateur allocation in Japan |
| 2 m | 144.000-146.000 MHz | (not 144-148 as in the IARU R3 table) |
| 70 cm | 430.000-440.000 MHz | |

Out of scope here: 2200 m (135.7-137.8 kHz is a Japanese amateur band too, but the radio does not transmit there) and 1200 MHz and up.

### Sources (checked 2026-12-22)

* **Primary (MIC):** the Ministry of Internal Affairs and Communications chart "アマチュア業務に使用する電波の型式及び周波数の使用区別"
  (令和5年3月22日総務省告示第80号, in force 2023-09-25; "最終改正 令和7年7月17日総務省告示第259号"),
  <https://www.soumu.go.jp/main_content/001040318.pdf>. Every edge of the table above was read off this chart (rendered at 300 dpi):
  135.7/137.8, 472/479, 1800/1830/1875, 1907.5/1912.5 kHz; 3500/3530/3580, 3599/3612, 3662/3687 kHz; 3702/3716, 3745/3770,
  3791/3805 kHz; 7000/7030/7200 kHz; 10.1/10.12/10.15, 14.0/14.07/14.35, 18.068/18.08/18.168, 21.0/21.07/21.45, 24.89/24.9/24.99,
  28.0 .. 29.7, 50.0 .. 54.0, 144.0 .. 146.0, 430.0 .. 440.0 MHz. The text of the notice itself
  (<https://www.tele.soumu.go.jp/resource/j/others/ama_social_contribution/r05_80.pdf>) and the MIC band-plan PDF on the same server
  answered HTTP 403 to the build host, so they were **not** read; the MIC Tokai bureau page
  (<https://www.soumu.go.jp/soutsu/tokai/denpa/siyoukubetu/index.html>) confirms that Notice No. 80 of 2023 is the one in force.
  The 2025 amendment (Notice No. 259) changed only repeater segments at 2.4 / 5.7 / 10 GHz (MIC press release
  <https://www.soumu.go.jp/menu_news/s-news/01kiban14_02000715.html>, 2025-07-17: amends Notice No. 80, microwave bands only).
* **Secondary (JARL):** JARL amateur band plan in force 2025-07-17 ("令和7年7月17日施行"),
  <https://www.jarl.org/Japanese/A_Shiryo/A-3_Band_Plan/bandplan20250717.pdf> (text extracted and read): the same edges for 135 kHz,
  475 kHz, 1.9 MHz (1800-1875, 1907.5-1912.5), 3.5 MHz (3500-3580, 3599-3612, 3662-3687), 3.8 MHz (3702-3716, 3745-3770, 3791-3805),
  7, 10, 14, 18, 21, 24, 28 (28.00-29.70), 50 (50.00-54.00), 144 (144.00-146.00) and 430 MHz (430.00-440.00). JARL notes its plan may be
  written differently from the MIC notice; the band edges agree. The 2023 changes (CW-only 3500-3530, narrow-band all modes 3530-3580 and
  3662-3687, data allowed on 3.8 MHz) are from JARL's explanation of the 2023-09-25 plan
  (<https://www.jarl.org/Japanese/A_Shiryo/A-3_Band_Plan/bandplan20230925_gaiyou.pdf>, via the search result summary; a direct fetch
  answered 404 on 2026-12-22).
* As for the other tables: the band plan is a warning boundary, not a licence; licence class, power and the mode sub-bands of the notice
  (CW-only and narrow-band segments, the 200 Hz / 500 Hz / 2 kHz / 3 kHz bandwidth limits) are not checked by the radio.

### How the radio knows it is a Japanese one (the default)

The product firmware is one binary for the EU and JA packages. What differs on a J radio is the **bootloader**: the JA packages carry the
same bootloader build re-keyed with ICOM's J family ID block (`tools/blrekey.py`; model key `Q70RBTXTFUZ0LTF2` + `SX4075 V4.52-J00` at
body +0x40, against `JEBA88IP1BQAY3AV` + `SX4075 V4.52-E00` for E; `docs/REGIONS.md` 1 and 4). That key is enforced everywhere: ICOM's
updater, our installer (package key = key of the bootloader in flash), `blupdate` (same key as the running bootloader) and Restore ICOM
all refuse the other family. So the key of the running bootloader is a reliable, permanent mark of a JA install.

`rtcore/boot.c bl_family_read()` reads it once at the start, before anything may reuse that RAM: the bootloader runs from its RAM image
at 0x20005000 and hands over from there, so its ID block is still at 0x20005040. Japan is recognised only if the service block (r1) was
valid, the descriptor `O705BL` is at +0x60, the tag starts `SX4075 V` and the key is the J key; anything else (E key, no bootloader, the
monitor / emulator without an image, a damaged descriptor) is "unknown" and the default stays IARU R1. Log line:
`boot: bootloader family J (Japan) (ICOM ID block at 20005040)`, then `tx: band plan: Japan (region 4, the default of this radio, warning only)`.
Nothing is written, the bootloader and the sub-CPU firmware are unchanged.

Why not the alternative "the JA installer writes `region=4` into the settings": it would have to write EEPROM block S from the installer
(a new writer, a new failure mode in the install path), it would only work for that one install path (not for a firmware-main installed
from the bootloader menu, by OTA or from `recovery.dat`), it would be lost by a settings reset, and it would override a choice the
operator had already stored. The bootloader key needs no write and cannot disagree with the package family.

Explicit choice wins: a stored `region` (any of 1..4) is always used. Consequence of the change from v93 .. v98: those images did not
store `region=1` (it was a default), so a J radio that had explicitly chosen IARU R1 under them shows Japan after this update until R1 is
chosen again. On E radios nothing changes (no key = R1, as before). An older image reading `Zg=4` refuses the value and uses R1.

Tests: fw-tx `region` (Japan column, every segment edge and every gap), `region_keyed`, `app_region` (Japan warning texts), `region_menu`
("Japan" row), `region_family` (bootloader 0.7 re-keyed J: default Japan, row "Japan", 3.64 MHz warned; E: R1; MENU pick R1 wins);
fw-settings `region_key` (`Zg=1` and `Zg=4` stored), `region_old_text`, `region_family` (J + no key = 4, J + `Zg=1` = 1 across a
reboot, E = 1, damaged descriptor = 1); fw-state `readme_bandplans` (the README column, segments).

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

* Tables and class rule: `main/firmware/api/o705api.h` (`o705_hamb`, `o705_hamb_r2`, `o705_hamb_r3`, `o705_hamb_jp`, `o705_hamtab`, `o705_ham_of_r`, `o705_tx_freq_class_r`, `o705_region_name`).
* The family default: `main/firmware/rtcore/boot.c` (`bl_family_read`), `rtcore/tx.c` (`tx_reg_def`).
* RT-core: `main/firmware/rtcore/tx.c` (`tx_reg`, key `region` with the SEND-jack keys: `tx_send_check` / `tx_send_load` / `tx_setting`), stored form in `rtcore/eepcfg_keys.h` (`Zg`; since 2026-12-22 no default row: every value is stored).
* Application: `app/radio.c` (`rad_tx_reg`, `rad_tx_class`, `rad_tx_warn_text`), `app/menu.c` (row "Band plan", sent like the other RT-core keys).
* Tests: `emu/fw/test_fw_tx.py` (`region`, `region_keyed`, `app_region`, `region_menu`), `test_fw_settings.py` (`region_key`, `region_old_text`), `test_fw_ui.py` (`freq_region`).
* An API client that changes `region` through SETTINGS_PUT changes the RT-core's warning flags at once; the application's own colour copy
  (`rad_tx_reg`) follows when the setting is made in the MENU or after the next start (same as `txair`).
