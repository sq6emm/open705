# open705 — open firmware for the ICOM IC-705

**open705** is independent, open-source firmware for the ICOM IC-705. It replaces every programmable part of the
radio with its own code: the bootloader and main firmware (main CPU), the sub-CPU firmware, the FPGA design and the
IF-DSP program. It contains **no ICOM code**.

> **Experimental.** open705 runs on real radios, but it is young. Read the risks in
> [`docs/TESTER_README.txt`](docs/TESTER_README.txt) before installing. You can always go back to ICOM's firmware.

## What it does

- **Receive and transmit** SSB, CW (keyer, break-in), AM, FM and data modes on all bands.
- **Digital decoders on board:** FT8, FT4, WSPR, JT4, Q65, PI4, CW, RTTY, NAVTEX, ACARS, PSK, SSTV and weather fax.
  FreeDV is in progress.
- **APRS and D-PRS** with an offline OpenStreetMap map on the SD card ([`docs/APRS.md`](docs/APRS.md)).
- **PMR446** screen with CTCSS / DCS ([`docs/PMR.md`](docs/PMR.md)); FM tones for repeaters.
- **Connectivity:** WLAN (CI-V for hamlib / WSJT-X, API, console), USB, Bluetooth; spot reporting to PSKReporter and WSPRnet.
- **Clock** from GPS, NTP, DCF77 or e-CzasPL.
- **Auto power off** (MENU > System, off / 30 / 60 / 90 / 120 min) and **Backlight timer** (MENU > Display, off / 15 s .. 5 min); both off by default.
- **Settings** live in MENU and are stored in the radio's EEPROM; the operating state is kept about 2 s after a change.
  ICOM's calibration data is never written.

Transmit limits:
- **Fixed (hardware):** no transmit at 37.000-49.999 MHz (the drive filters notch the IF) or 200-390 MHz;
  60-69.99 MHz power is capped for the PA's safety.
- **Off by default, switch on in MENU:** the aviation band 108-137 MHz (MENU > Receiver > Airband TX) and PMR446
  (MENU > Receiver > PMR446 TX; then capped at 0.5 W, with a warning that it is not legal with this radio in the EU).
- Everywhere else the radio transmits; outside the amateur bands of the selected band plan (default IARU Region 1; Japan on a radio installed from the JA packages) it only warns.

### Band plans (transmit warnings)

MENU > Receiver > **Band plan** chooses which amateur bands the out-of-band warning uses (the colour of the main
frequency and the warning at key-up): **IARU R1** (Europe, Africa; default), **IARU R2** (Americas), **IARU R3**
(Asia, Pacific) or **Japan** (the default on a radio installed from the JA packages: the firmware recognises the Japanese-keyed
bootloader; a band plan chosen in MENU always wins). It is a warning only, nothing is blocked, and the fixed limits and the MENU unlocks above do not depend on it.
Edges in MHz, as the firmware uses them (sources, national differences and the exact rules: [`docs/BANDPLANS.md`](docs/BANDPLANS.md)):

<!-- bandplans:begin (checked against main/firmware/api/o705api.h by the test fw-state `readme_bandplans`) -->
| Band | R1 (default) | R2 | R3 | Japan |
|---|---|---|---|---|
| 630 m | 0.472-0.479 | 0.472-0.479 | 0.472-0.479 | 0.472-0.479 |
| 160 m | 1.810-2.000 | 1.800-2.000 | 1.800-2.000 | 1.800-1.875, 1.9075-1.9125 |
| 80 m | 3.500-3.800 | 3.500-4.000 | 3.500-3.900 | 3.500-3.580, 3.599-3.612, 3.662-3.687, 3.702-3.716, 3.745-3.770, 3.791-3.805 |
| 60 m | 5.3515-5.3665 | 5.3515-5.3665 | 5.3515-5.3665 | - |
| 40 m | 7.000-7.200 | 7.000-7.300 | 7.000-7.200 | 7.000-7.200 |
| 30 m | 10.100-10.150 | 10.100-10.150 | 10.100-10.150 | 10.100-10.150 |
| 20 m | 14.000-14.350 | 14.000-14.350 | 14.000-14.350 | 14.000-14.350 |
| 17 m | 18.068-18.168 | 18.068-18.168 | 18.068-18.168 | 18.068-18.168 |
| 15 m | 21.000-21.450 | 21.000-21.450 | 21.000-21.450 | 21.000-21.450 |
| 12 m | 24.890-24.990 | 24.890-24.990 | 24.890-24.990 | 24.890-24.990 |
| 10 m | 28.000-29.700 | 28.000-29.700 | 28.000-29.700 | 28.000-29.700 |
| 6 m | 50.000-52.000 | 50.000-54.000 | 50.000-54.000 | 50.000-54.000 |
| 4 m | 70.000-70.300 | - | - | - |
| 2 m | 144.000-146.000 | 144.000-148.000 | 144.000-148.000 | 144.000-146.000 |
| 70 cm | 430.000-440.000 | 420.000-450.000 | 430.000-440.000 | 430.000-440.000 |
<!-- bandplans:end -->

National allocations can be wider than these edges (for example 6 m up to 54 MHz or 4 m up to 70.5 MHz in some R1
countries); the radio then warns although your licence allows it. The warning is only a warning. 2200 m is not in any table.

## Installing

Download the latest [release](../../releases) and follow its notes.

- **From stock ICOM firmware 1.40 / 1.41:** copy the content of the release's `sdcard/` folder to the card
  (Japanese radio: `sdcard_JA/`), then run ICOM's *SD Card > Firmware Update* with `OPEN705_<version>_EU`.
- **Already on open705:** copy `OPEN705_<version>_UPD.dat` to the card root as `recovery.dat` and choose bootloader menu item 2.
- **Back to ICOM:** put ICOM's `705E141.dat` on the card as `recovery.dat` and choose bootloader menu item 3 "Restore ICOM".

Step by step: [`docs/INSTALL_FROM_ICOM.md`](docs/INSTALL_FROM_ICOM.md).

## Building

Everything builds in Docker; no ICOM file is needed.

```sh
ci/build.sh release      # the release in release.conf, checked byte for byte against the recorded SHA-256
ci/build.sh nightly      # today's sources
scripts/build_fw.sh      # product firmware only -> out/fw/OPEN705_<version>.FWM
scripts/test_all.sh      # every emulator test suite
```

Release builds are reproducible. Pushing a tag `vX.Y` builds the release defined in `release.conf` and publishes it
with the notes in `docs/releases/<tag>.md`; the steps are in the header of `release.conf`.

## Repository

| Path | Content |
|---|---|
| `main/` | main CPU: bootloader, product firmware, diagnostics, installer, decoders |
| `sub/` | sub-CPU firmware |
| `fpga/` | FPGA design |
| `dsp/` | IF-DSP program |
| `emu/` | emulator and test suites |
| `tools/`, `scripts/`, `ci/` | packaging, build and test scripts |
| `docs/` | design documents; [`STATUS.md`](docs/STATUS.md) is the history |

## Legal

GNU General Public License v3.0 or later ([`LICENSE`](LICENSE)); third-party parts in [`NOTICE`](NOTICE).
open705 uses facts found by reverse engineering (data tables, register sequences, timings, file formats), never ICOM
code. ICOM and IC-705 are trademarks of Icom Incorporated; this project is not affiliated with or endorsed by Icom.

73 de SQ6EMM
