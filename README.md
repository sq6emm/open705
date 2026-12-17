# open705 — open firmware for the ICOM IC-705

**open705** is an independent, open-source firmware for the ICOM IC-705 HF/VHF/UHF portable transceiver.
It replaces every programmable part of the radio with its own code:

| Part | Chip | open705 component |
|---|---|---|
| Bootloader | main CPU, Renesas RZ/A1H, flash `0x000000-0x0FFFFF` | `boot/` + `svc/` |
| Main firmware | main CPU, flash `0x100000-` | `fw/` (product firmware), `diag/` (diagnostics) |
| Sub-CPU firmware | STM32L0 on the front unit | `subcpu/` |
| FPGA | Intel Cyclone 10 LP 10CL025 (IC521) | `fpga/` |
| IF-DSP program | Analog Devices SHARC ADSP-21478 (IC202) | `ifdsp/` |

The radio receives and transmits on all of its bands with its own receiver, transmitter, DSP and FPGA signal path.
It also has digital-mode decoders on board, a touch UI, WLAN, USB and Bluetooth.

> **Experimental.** open705 runs on real radios, but it is young. It has a test-release status: read the risks in
> [`docs/TESTER_README.txt`](docs/TESTER_README.txt) before installing. You can always go back to ICOM's firmware.

## Features (release v0.1, firmware 20261217v01)

- **Receive and transmit:** SSB, CW (with keyer and break-in), AM, FM and data modes. All bands; transmit at any
  frequency, with a warning outside the amateur bands.
- **Built-in digital decoders:** FT8, FT4, WSPR, JT4, Q65, PI4, CW. Plus the DCF77 and e-CzasPL time signals.
- **Display:** spectrum scope and waterfall. Touch UI with an on-screen keyboard.
- **Settings:** every setting lives in MENU and is stored in the radio's EEPROM. ICOM's calibration data is never written.
- **WLAN:** station or access point (DHCP server). CI-V (hamlib model 3085) and the open705 API on TCP port 50705.
- **USB:** two serial ports — the service console and CI-V / API.
- **Bluetooth:** CI-V over the serial profile; headsets over HFP (experimental).
- **Battery:** charged while the radio is on.

## Installing

Download a release (see [Releases](../../releases)): `open705_<tag>_<version>.zip`.

- **From stock ICOM firmware 1.40 / 1.41:** use package A `OPEN705_<version>.dat` with ICOM's own
  *SD Card > Firmware Update*. Step by step: [`docs/TESTER_README.txt`](docs/TESTER_README.txt).
- **A radio already running open705:** use package B `OPEN705_<version>_UPD.dat`. Copy it to the card root as
  `recovery.dat`, then choose bootloader menu item 2.
- **Back to ICOM:** put ICOM's official `705E141.dat` on the card as `recovery.dat` and choose bootloader menu item 3
  "Restore ICOM". Full walk-through, from open705 to ICOM 1.41 and back: [`docs/INSTALL_FROM_ICOM.md`](docs/INSTALL_FROM_ICOM.md).

## Building

Everything builds in Docker; the host needs only `sh`, `docker` and coreutils. **No ICOM file is needed.**
The few format bytes of ICOM's SD update container are RE-derived constants in `tools/icom_format.py`.

```sh
ci/build.sh release      # the release in release.conf (v0.1); fails unless it reproduces the recorded SHA-256
ci/build.sh nightly      # today's sources as version <date>v00
ci/build.sh bootloader   # the bootloader from source (a check)
```

Output: `dist/open705_<tag>_<version>.zip`, plus the `.dat` packages and SHA-256 sums.

Release builds are **reproducible byte for byte**: tag `v0.1` rebuilds `OPEN705_20261217v01.dat` with the same
SHA-256 as the copy installed on radios. Two inputs of a release are pinned binaries in `prebuilt/` and `diag/`:
- the bootloader, because every installed radio checks the bootloader build id;
- the sub-CPU image.

Development builds and tests (they use the full tools image from `Dockerfile`):

```sh
./build_fw.sh            # product firmware  -> out/fw/OPEN705_<version>.FWM
./build.sh               # bootloader        -> out/open705_bootloader.bin
./build_diag.sh          # diagnostics       -> out/open705_diag.fwm
./build_all.sh && ./test_all.sh               # everything + every emulator suite
```

The emulator test suites (`emu/`) run the real images on models of the radio's hardware. Some reference
tests compare against ICOM's original firmware; they need `inputs/705E140.dat`, which you must supply
yourself. Without it they are skipped.

## Continuous integration

| Workflow | When | What |
|---|---|---|
| [`nightly`](.github/workflows/nightly.yml) | every push to `main`, every pull request, daily at 02:17 UTC | builds the packages (artifact); the daily run also publishes the rolling **nightly** pre-release |
| [`release`](.github/workflows/release.yml) | a pushed tag `vX.Y` | builds the release defined in `release.conf` and checks its SHA-256; only then publishes the GitHub release, with notes from `docs/releases/<tag>.md` |

To make a release:
1. Set `TAG`, `FW_VERSION`, `REL_VERSION` and the expected SHA-256 in `release.conf`.
2. Add `docs/releases/<tag>.md`.
3. Commit, then push the tag.

## Repository layout

| Path | Content |
|---|---|
| `boot/`, `svc/` | bootloader: start code in flash block 0; bootloader body (SD, flash, menu, USB console, install / Restore ICOM) |
| `fw/` | product firmware (firmware-main): `rtcore/` hardware layer, `app/` UI, `api/` API, `images/` built-in FPGA + IF-DSP images |
| `drv/` | drivers shared by the firmware and the diagnostics (sub-CPU link, DSP/FPGA boot, RF bus, I²C) |
| `digi/` | digital-mode library (FT8, FT4, WSPR, JT4, Q65, PI4, CW, time signals) |
| `diag/` | diagnostics firmware: every hardware function with PASS / FAIL / SKIP |
| `inst/` | the installer that package A / B carries |
| `subcpu/` | sub-CPU firmware (STM32L0), its programmer and models |
| `fpga/` | FPGA design (Verilog, Quartus project, simulation) |
| `ifdsp/` | IF-DSP program (SHARC assembly), assembler / simulator tools, notes |
| `probes/` | small hardware probes run from the bootloader console |
| `emu/` | emulator and test suites (bootloader, firmware, diagnostics, UI, audio, DSP/FPGA) |
| `tools/` | packaging (`mkrelease.py`, `fwmpack.py`, `icom_format.py`), PC console tools |
| `ci/`, `.github/` | CI build script, build image, workflows |
| `prebuilt/` | pinned release inputs (bootloader 0.3) |
| `docs/` | design documents: [`BOOTLOADER.md`](docs/BOOTLOADER.md), [`RELEASE_PACKAGES.md`](docs/RELEASE_PACKAGES.md), [`API.md`](docs/API.md), [`HW_FACTS.md`](docs/HW_FACTS.md), [`STATUS.md`](docs/STATUS.md) (history) |

## Legal

open705 is licensed under the **GNU General Public License v3.0 or later** ([`LICENSE`](LICENSE)). Third-party parts
are listed in [`NOTICE`](NOTICE).

open705 contains **no ICOM code**. It uses facts found by reverse engineering: data tables, register sequences,
timings and file-format constants. ICOM's firmware files, the service manual and vendor datasheets are not part of
this repository ([`docs/DATASHEETS.md`](docs/DATASHEETS.md)).

ICOM and IC-705 are trademarks of Icom Incorporated. This project is not affiliated with or endorsed by Icom.

73 de SQ6EMM
