#!/bin/sh
# Build the open705 bootloader inside the tools container. Run from the repository root (Docker only)
# Needs no ICOM file: the format bytes are tools/icom_format.py. With inputs/705E140.dat
# present, out/open705_install.dat (the bootloader-0.2 ICOM-container installer, local only) is built too.
set -e
cd "$(dirname "$0")/.."
mkdir -p build out
ICOMDAT=inputs/705E140.dat; [ -f "$ICOMDAT" ] || ICOMDAT=-
# build id = hash of all image sources -> identical sources give a byte-identical image and .dat
# (main/bootloader/core/disp.c includes the LCD / sub-CPU sources of main/probes/common: they are image sources too)
SHARED="main/common/splash.h main/common/splash_art.h main/probes/common/lcd.c main/probes/common/lcd.h main/probes/common/lcd_seq.h main/probes/common/subcpu.c main/probes/common/subcpu.h main/probes/common/probe.h main/probes/panel/touch.c main/probes/panel/touch.h"
# full build id = SHA-256 of that list; the short id (version text, file names) is its first 12 digits; `ver` prints both
IDFULL=$( (find main/bootloader/core main/bootloader/start -type f; ls $SHARED tools/mkbl.py tools/mkfwm.py tools/ic_rza1_repack.py tools/icom_rza1_decode.py) | LC_ALL=C sort | xargs sha256sum | sha256sum | cut -c1-64)
# BUILD_ID_OVERRIDE=<id>: build with this full id instead (proof that a change moved files but not code: same id = same image bytes)
IDFULL="${BUILD_ID_OVERRIDE:-$IDFULL}"
ID=$(echo "$IDFULL" | cut -c1-12)
BLVER="bootloader 0.7"
# build/ is emptied first, except what other parts of the tree keep there: build/stale_* (kept copies),
# build/diag* (diagnostics, scripts/build_diag.sh), build/m_dvdsp_ref (emu/diag/m_dvdsp_ref/build.sh).
# KEEP_BUILD=1: remove only the bootloader's own outputs (other work in build/ - fw, inst, release, probes - stays)
CLEAN="find build -mindepth 1 -maxdepth 1 ! -name 'stale_*' ! -name 'diag*' ! -name m_dvdsp_ref -exec rm -rf {} + &&"
[ "${KEEP_BUILD:-0}" = 1 ] && CLEAN="rm -rf build/*.o build/usb build/mon build/fatfs build/svc.bin build/svc.elf build/svc.map build/svc.sym build/boot build/boot.bin build/boot.sym &&"
scripts/dk.sh build sh -c "$CLEAN python3 tools/icom_format.py hdr build/icom_hdr.bin && make -C main/bootloader/core -j8 B=../../../build BUILD_ID=$ID BUILD_ID_FULL=$IDFULL"
echo "build id $ID ($IDFULL)"
# start code (main/bootloader/start/) + the body built above -> 1 MiB flash region image + SD-installable .dat (tools/mkbl.py)
scripts/dk.sh boot make -C main/bootloader/start B=../../../build/boot > out/boot.log 2>&1 || { cat out/boot.log; exit 1; }
if [ "$ICOMDAT" = - ]; then MKBL="tools/blregion.py build/boot.bin build/svc.bin out/"; else MKBL="tools/mkbl.py build/boot.bin build/svc.bin $ICOMDAT out/"; fi
scripts/dk.sh mkbl python3 $MKBL "$BLVER $ID" > out/mkbl.log 2>&1 || { cat out/mkbl.log; exit 1; }
tail -n 2 out/mkbl.log
# test firmware-main packages for the emulator tests and the shared-emulator run (emu/fwmdummy)
scripts/dk.sh fwmdummy sh emu/fwmdummy/build.sh > out/fwmdummy.log 2>&1 || { cat out/fwmdummy.log; exit 1; }
# probes: RAM blobs for the monitor's load-and-run (every main/probes/<name>/ with a probe.mk, see main/probes/Makefile).
# They bind to this very bootloader build (build/svc.sym + svc.bin). A probe that fails to build does not fail the image build.
if [ -f main/probes/Makefile ]; then
  scripts/dk.sh probes make -k -C main/probes B=../../build/probes > out/probes.log 2>&1 || echo "probes: BUILD ERRORS - see out/probes.log"
  grep -E "^probe |error" out/probes.log | cut -c1-160
fi
