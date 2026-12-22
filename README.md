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
- **Settings** live in MENU and are stored in the radio's EEPROM; the operating state is kept about 2 s after a change.
  ICOM's calibration data is never written.

Transmit limits:
- **Fixed (hardware):** no transmit at 37.000-49.999 MHz (the drive filters notch the IF) or 200-390 MHz;
  60-69.99 MHz power is capped for the PA's safety.
- **Off by default, switch on in MENU:** the aviation band 108-137 MHz (MENU > Receiver > Airband TX) and PMR446
  (MENU > Receiver > PMR446 TX; then capped at 0.5 W, with a warning that it is not legal with this radio in the EU).
- Everywhere else the radio transmits; outside the IARU Region 1 amateur bands it only warns.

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
