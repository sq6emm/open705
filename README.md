# open705 — open firmware for the ICOM IC-705

**open705** is an independent, open-source firmware for the ICOM IC-705 HF/VHF/UHF portable transceiver.
It replaces every programmable part of the radio with its own code:

| Part | Chip | open705 component |
|---|---|---|
| Bootloader | main CPU, Renesas RZ/A1H, flash `0x000000-0x0FFFFF` | `main/bootloader/start/` + `main/bootloader/core/` |
| Main firmware | main CPU, flash `0x100000-` | `main/firmware/` (product firmware), `main/diag/` (diagnostics) |
| Sub-CPU firmware | STM32L0 on the front unit | `sub/` |
| FPGA | Intel Cyclone 10 LP 10CL025 (IC521) | `fpga/` |
| IF-DSP program | Analog Devices SHARC ADSP-21478 (IC202) | `dsp/` |

The radio receives and transmits on all of its bands with its own receiver, transmitter, DSP and FPGA signal path.
It also has digital-mode decoders on board, a touch UI, WLAN, USB and Bluetooth.

> **Experimental.** open705 runs on real radios, but it is young. It has a test-release status: read the risks in
> [`docs/TESTER_README.txt`](docs/TESTER_README.txt) before installing. You can always go back to ICOM's firmware.

## Features (release v0.5, firmware 20261221v91, bootloader 0.7)

- **Receive and transmit:** SSB, CW (with keyer and break-in), AM, FM and data modes (USB-D: wide filter, AGC fast, NB / NR
  off, transmit from USB audio only). All bands; transmit at any frequency except PMR446 (below), with a warning outside the amateur bands.
- **PMR446:** a PMR screen (MODE sheet > PMR): 16 channels, CTCSS / DCS per channel with a tone squelch in our IF-DSP, scan with a
  busy-stop. **Receive only** - licence-free PMR446 is for type-approved handhelds with an integral antenna (<= 0.5 W ERP), not
  the IC-705: transmit there is blocked (an explicit MENU unlock caps it at 0.5 W, not legal in the EU). FM TONE / TSQL / DTCS for
  repeaters (MENU > FM tones). docs/PMR.md.
- **Split, RIT / dTX and XFC**, also over CI-V (WSJT-X "Split Operation: Rig" works).
- **Built-in digital decoders:** FT8, FT4, WSPR, JT4, Q65 (sub-modes 15A-C, 30A-D, 60A-E), PI4, CW, RTTY (45 / 50 / 75 Bd),
  NAVTEX / SITOR-B (with the message list), ACARS (VHF airband, AM), PSK31 / 63 / 125, SSTV (Martin, Scottie, Robot, PD) and
  WEFAX weather fax. SSTV and fax pictures are shown on their own view and saved to the SD card as BMP.
- **FreeDV digital voice** (700D, 700E, 1600; codec2 1.3.0 on the main CPU): the MODE sheet's FreeDV tile; sync, SNR, BER, the
  received text, squelch. Decoding and encoding are complete; speech to the speaker and the modem signal to the transmitter wait
  for the CPU audio paths ([`docs/FREEDV.md`](docs/FREEDV.md)).
- **Spot reporting** over WLAN: decodes to PSKReporter, WSPR decodes to WSPRnet (MENU > Spots; call entered by hand,
  locator from GPS or entered by hand; off by default).
- **APRS and D-PRS:** receive and transmit (AFSK 1200 / D-STAR GMSK slow data, no D-STAR voice): station list with distance and
  bearing, messages with acks, beacons (manual, timed, smart beaconing), and an offline map from OpenStreetMap data on the SD card
  (MPAD key; maps made with tools/maps/mkmap.sh; docs/APRS.md). Transmit off by default.
- **Clock:** UTC from GPS, NTP over WLAN, or the DCF77 and e-CzasPL time signals (MENU > Time).
- **Display:** a minimal home screen. It shows the frequency up to 999 GHz above a colour 3D waterfall. The mode and
  filter chips show the current values, and tapping a chip opens its menu. The S-meter reads in S units.
  The touch UI has an on-screen keyboard.
- **Settings:** every setting lives in MENU and is stored in the radio's EEPROM. ICOM's calibration data is never written.
- **WLAN:** station or access point (DHCP server). CI-V (hamlib model 3085) and the open705 API on TCP port 50705; the
  service console (the USB console's commands) on TCP port 50706.
- **USB:** two serial ports — the service console and CI-V / API.
- **Bluetooth:** CI-V over the serial profile; headsets over HFP (experimental).
- **SEND jack:** keys an amplifier while transmitting; shorting it to ground transmits; TX delay for amplifier relays
  (MENU > Receiver). Transmit on the aviation band 108-137 MHz is blocked unless MENU > Receiver > Airband TX unlocks it.
- **Battery:** charged while the radio is on.

## Installing

Download a release (see [Releases](../../releases)): `open705_<tag>_<version>.zip`.

- **From stock ICOM firmware 1.40 / 1.41** (since v0.5 in two steps, with two files and one ICOM update): copy the
  content of the release folder `sdcard/` to the card (J radio: `sdcard_JA/`). This puts `recovery.dat` (package B)
  in the root and `IC-705/OPEN705_<version>_EU.dat` (package A). Then run ICOM's own *SD Card > Firmware Update* with
  `OPEN705_<version>_EU`. Package A writes the bootloader and a small step-1 installer, and the bootloader then
  installs `recovery.dat` by itself. Up to v0.4, package A was `OPEN705_<version>.dat`, in one step. Step by step:
  [`docs/TESTER_README.txt`](docs/TESTER_README.txt), [`docs/INSTALL_FROM_ICOM.md`](docs/INSTALL_FROM_ICOM.md).
- **A radio already running open705:** use package B `OPEN705_<version>_UPD.dat`. Copy it to the card root as
  `recovery.dat`, then choose bootloader menu item 2. Package B installs only over the bootloader it carries (v0.5:
  bootloader 0.7). Package B refuses an older bootloader before it writes anything. If the radio has an older
  bootloader, update it first with `blupdate` (see [`docs/BOOTLOADER.md`](docs/BOOTLOADER.md)), or use
  `OPEN705_<version>_UPD_WITH_BL07.dat` with the token file. The release notes explain both.
- **Back to ICOM:** put ICOM's official `705E141.dat` on the card as `recovery.dat` and choose bootloader menu item 3
  "Restore ICOM". Full walk-through, from open705 to ICOM 1.41 and back: [`docs/INSTALL_FROM_ICOM.md`](docs/INSTALL_FROM_ICOM.md).

## Building

Everything builds in Docker; the host needs only `sh`, `docker` and coreutils. **No ICOM file is needed.**
The few format bytes of ICOM's SD update container are RE-derived constants in `tools/icom_format.py`.

```sh
ci/build.sh release      # the release in release.conf; fails unless it reproduces the recorded SHA-256
ci/build.sh nightly      # today's sources as version <date>v00, bootloader NIGHTLY_BL_IMAGE from release.conf
ci/build.sh bootloader   # the bootloader from source (a check)
```

Output: `dist/open705_<tag>_<version>.zip`, plus the `.dat` packages and SHA-256 sums.

Release builds are **reproducible byte for byte**: a checkout of tag `v0.5` rebuilds `OPEN705_20261221v91_EU.dat` with the same
SHA-256 as the copy installed on radios. The bootloader, firmware and sub-CPU parts are stored with deflate (zlib of the
pinned `ci/Dockerfile` image). Two inputs of a release are pinned binaries in `prebuilt/` and `main/diag/`:
- the bootloader, because every installed radio checks the bootloader build id;
- the sub-CPU image.

Development builds and tests (they use the full tools image from `Dockerfile`). The scripts live in `scripts/` and
can be started from any directory; they work on the repository they belong to:

```sh
scripts/build_fw.sh            # product firmware  (main/firmware/)         -> out/fw/OPEN705_<version>.FWM
scripts/build.sh               # bootloader        (main/bootloader/)       -> out/open705_bootloader.bin
scripts/build_diag.sh          # diagnostics       (main/diag/)             -> out/open705_diag.fwm
tools/sync_sub_image.sh        # sub-CPU firmware  (sub/) + check of the copy embedded in main/diag/
dsp/docker.sh build sh build.sh   # IF-DSP programs (dsp/)                  -> out/ifdsp/
scripts/build_all.sh && scripts/test_all.sh   # everything + every emulator suite (scripts/test_all.sh fw: the product firmware suites)
scripts/dk.sh <task> <command>    # any command in the tools container
```

`BUILD_ID_OVERRIDE=<id>` builds with a fixed build id instead of the hash of the sources (`scripts/build.sh`,
`scripts/build_fw.sh`, `scripts/build_diag.sh`, `tools/build_release.sh`): two trees whose sources differ only in
file locations or comments then give byte-identical images.

The emulator test suites (`emu/`) run the real images on models of the radio's hardware. Some reference
tests compare against ICOM's original firmware; they need `inputs/705E140.dat`, which you must supply
yourself. Without it they are skipped.

## Continuous integration

| Workflow | When | What |
|---|---|---|
| [`nightly`](.github/workflows/nightly.yml) | every push to `main`, every pull request, daily at 02:17 UTC | builds the packages (artifact); the daily run also publishes the rolling **nightly** pre-release |
| [`release`](.github/workflows/release.yml) | a pushed tag `vX.Y` | builds the release defined in `release.conf` and checks its SHA-256; only then publishes the GitHub release, with notes from `docs/releases/<tag>.md` |

To make a release:
1. Set `TAG`, `FW_VERSION` and `REL_VERSION` in `release.conf`. Leave the `EXPECT_SHA256_*` empty for the first
   build of a new release: `ci/build.sh release` then skips the comparison and prints the SHA-256 of the packages
   (`NEW <file> <sum>`). Record those sums in `release.conf`; from then on every build of that tag must reproduce them.
2. Add `docs/releases/<tag>.md`.
3. Commit, then push the tag.

`release.conf` holds the latest release (now `v0.5`) and the bootloader of the nightly builds (`NIGHTLY_BL_IMAGE`).
Earlier releases are kept there as comments: since the
2026-12-17 restructure (new source paths, so new build ids) only a checkout of tag `v0.1` reproduces v0.1's packages.
If `TAG` is empty, `ci/build.sh release` refuses to run and the `release` workflow fails with that message.

## Repository layout

One top-level directory per chip: everything under `main/` runs on the main CPU, `sub/` on the sub-CPU, `fpga/` in the
FPGA and `dsp/` on the IF-DSP. The rest is host-side: emulator, tools, build scripts, documents.

| Path | Runs on | Content |
|---|---|---|
| `main/bootloader/start/` | main CPU (RZ/A1H) | bootloader start code in flash block 0 (vectors, XIP part, RAM part) |
| `main/bootloader/core/` | main CPU | bootloader body: SD, flash, menu, USB console, install / Restore ICOM (symbols and outputs still say `svc`, its historical name) |
| `main/firmware/` | main CPU | product firmware (firmware-main): `rtcore/` hardware layer, `app/` UI, `api/` API, `dg/` decoder glue, `fdv/` FreeDV glue, `ui/` layouts, `images/` built-in FPGA + IF-DSP images |
| `main/diag/` | main CPU | diagnostics firmware: every hardware function with PASS / FAIL / SKIP |
| `main/installer/` | main CPU | the installer that package A / B carries |
| `main/drivers/` | main CPU | drivers shared by the firmware, the diagnostics and the installer (sub-CPU link and programmer, DSP/FPGA boot, RF bus, I²C) |
| `main/digi/` | main CPU | digital-mode library (FT8, FT4, WSPR, JT4, Q65, PI4, CW, time signals); RTTY, NAVTEX, ACARS, PSK, SSTV, WEFAX are in `main/firmware/dg/dgx*.c` |
| `main/codec2/` | main CPU | FreeDV: the port of codec2 1.3.0 (700D, 700E, 1600; LGPL-2.1) with its freestanding maths and heap; the reference comparison with upstream |
| `main/probes/` | main CPU | small hardware probes run from the bootloader console |
| `main/fonts/` | (data) | the Nunito UI font, rasterized at build time |
| `sub/` | sub-CPU (STM32L0) | sub-CPU firmware, its bootloader, the programmer the main CPU runs, models and tests |
| `fpga/` | FPGA (Cyclone 10 LP) | FPGA design (Verilog, Quartus project, simulation) |
| `dsp/` | IF-DSP (SHARC ADSP-21478) | IF-DSP program (SHARC assembly), assembler / simulator tools, notes |
| `emu/` | host | emulator and test suites (bootloader, firmware, diagnostics, UI, audio, DSP/FPGA) |
| `tools/` | host | packaging (`mkrelease.py`, `fwmpack.py`, `icom_format.py`, `build_release.sh`), PC console tools |
| `scripts/` | host | development build and test scripts (`build.sh`, `build_fw.sh`, `build_diag.sh`, `test_all.sh`, `dk.sh`, ...) |
| `ci/`, `.github/` | host | CI build script (the entry point), build image, workflows |
| `prebuilt/` | | pinned release inputs (bootloader 0.7 for v0.5, 0.6 for v0.4, 0.5 for v0.3, 0.4 for v0.2, 0.3 for v0.1) |
| `docs/` | | design documents: [`BOOTLOADER.md`](docs/BOOTLOADER.md), [`RELEASE_PACKAGES.md`](docs/RELEASE_PACKAGES.md), [`API.md`](docs/API.md), [`HW_FACTS.md`](docs/HW_FACTS.md), [`STATUS.md`](docs/STATUS.md) (history) |

## Legal

open705 is licensed under the **GNU General Public License v3.0 or later** ([`LICENSE`](LICENSE)). Third-party parts
are listed in [`NOTICE`](NOTICE).

open705 contains **no ICOM code**. It uses facts found by reverse engineering: data tables, register sequences,
timings and file-format constants. ICOM's firmware files, the service manual and vendor datasheets are not part of
this repository ([`docs/DATASHEETS.md`](docs/DATASHEETS.md)).

ICOM and IC-705 are trademarks of Icom Incorporated. This project is not affiliated with or endorsed by Icom.

73 de SQ6EMM
